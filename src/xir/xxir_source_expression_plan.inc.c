/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_expression_plan.inc.c - Collected expression plans with read provenance
 */
static bool source_plan_soft_numeric(SourceContext *ctx,SourceExpressionPlan *plan,bool *soft) {
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    *soft=plan->integer.present || plan->decimal.node || source_form(ctx, plan->syntax)==AST_TERNARY;
    if (*soft || !plan->left) return true;
    bool left=false,right=false;
    if (!source_plan_soft_numeric(ctx,plan->left,&left)) return false;
    if (source_form(ctx, plan->syntax)==AST_GROUPING) {*soft=left;return true;}
    if (!plan->right || (source_form(ctx, plan->syntax)>=AST_BINARY_EQ && source_form(ctx, plan->syntax)<=AST_BINARY_GE)) return true;
    if (!source_plan_soft_numeric(ctx,plan->right,&right)) return false;
    *soft=left && right;return true;
}
static bool source_plan_numeric_prepare(SourceContext *ctx,SourceExpressionPlan *plan,SourceExpectedType hint,bool defaults) {
    if (plan->type_ready) return true;
    if (!plan->integer.present && !plan->decimal.node) return true;
    SourceNumericRequest request={plan->integer.present ? &plan->integer : NULL,
        plan->decimal.node ? &plan->decimal : NULL,hint,defaults};
    if (!source_hir_literal(ctx,plan->syntax,&request,&plan->numeric)) return false;
    if (plan->numeric.kind) {plan->type_ready=true;plan->ground_type=plan->numeric.type;}
    return true;
}
/* Recipe temporaries are needed only after both children have been prepared. */
static bool source_plan_conditional_recipe(SourceContext *ctx,SourceExpressionPlan *plan,SourceExpectedType hint) {
    XrXirTypedConditional recipe;
    if (!source_conditional_check(ctx,plan->syntax,plan->left->ground_type,plan->right->ground_type,hint,&recipe)) return false;
    XrXirTypedConditional *recorded_recipe=source_recipe_storage(ctx,1,sizeof(*recorded_recipe));
    if (!recorded_recipe) return false;
    *recorded_recipe=recipe;plan->conditional=recorded_recipe;plan->type_ready=true;plan->ground_type=recipe.result;
    return true;
}
static bool source_plan_binary_recipe(SourceContext *ctx,SourceExpressionPlan *plan,
    SourceExpressionPlan *left,SourceExpressionPlan *right) {
    XrXirTypedBinary recipe;
    if (!source_binary_check(ctx,plan->syntax,source_form(ctx, plan->syntax),left->ground_type,right->ground_type,&recipe)) return false;
    if (ctx->diagnostic.status!=XR_XIR_OK) return false;
    SourceExpressionStorage *storage=ctx->bodies[ctx->function].expressions;
    if (!storage || plan->owner!=ctx->function)
        return source_fail(ctx,plan->syntax,XR_XIR_BAD_STRUCTURE,"binary recipe has no expression owner");
    /* The open expression block and its recipes survive discarded statements
     * together. Never reuse a discarded plan's already assigned record. */
    XrXirTypedBinary *recorded_recipe=storage->binary_spare;
    if (recorded_recipe) storage->binary_spare=NULL;
    else {
        uint32_t count=storage->binary_started ? 2 : 1;
        recorded_recipe=source_recipe_storage(ctx,count,sizeof(*recorded_recipe));
        if (!recorded_recipe) return false;
        storage->binary_started=true;
        if (count==2) storage->binary_spare=recorded_recipe+1;
    }
    *recorded_recipe=recipe;plan->binary=recorded_recipe;plan->type_ready=true;plan->ground_type=recipe.result;
    return true;
}
/* Whether a type is known only once the expression is checked. An expression
 * of literals alone is not such a case: an expected type settles it. */
static bool source_plan_awaits_check(const SourceContext *ctx, const SourceExpressionPlan *plan) {
    if (plan->type_ready || source_literal_operand(ctx, plan->syntax,0)) return false;
    AstNodeType type=source_form(ctx, plan->syntax);
    if (!plan->left) return true;
    if (type==AST_GROUPING) return source_plan_awaits_check(ctx, plan->left);
    if (!plan->right || (type!=AST_TERNARY && (type<AST_BINARY_ADD || type>AST_BINARY_GE))) return true;
    return source_plan_awaits_check(ctx, plan->left) || source_plan_awaits_check(ctx, plan->right);
}
static bool source_literal_has_decimal(const SourceContext *ctx, const SourceExpressionPlan *plan) {
    if (plan->decimal.node) return true;
    if (!plan->left || !source_literal_operand(ctx, plan->syntax,0)) return false;
    bool shift=source_form(ctx, plan->syntax)==AST_BINARY_LSHIFT || source_form(ctx, plan->syntax)==AST_BINARY_RSHIFT;
    return source_literal_has_decimal(ctx, plan->left) || (!shift && plan->right && source_literal_has_decimal(ctx, plan->right));
}
static bool source_plan_binary_prepare(SourceContext *ctx,SourceExpressionPlan *plan,SourceExpectedType hint,bool defaults) {
    if (plan->state==SOURCE_TERM_GROUND) return true;
    if (source_form(ctx, plan->syntax)==AST_TERNARY && plan->left && plan->right) {
        if (plan->conditional) return true;
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (!source_plan_binary_prepare(ctx,plan->left,hint,defaults) ||
            !source_plan_numeric_prepare(ctx,plan->left,hint,defaults) ||
            !source_plan_binary_prepare(ctx,plan->right,hint,defaults) ||
            !source_plan_numeric_prepare(ctx,plan->right,hint,defaults)) return false;
        if (!plan->left->type_ready || !plan->right->type_ready) return true;
        return source_plan_conditional_recipe(ctx,plan,hint);
    }
    if (source_form(ctx, plan->syntax)==AST_GROUPING && plan->left) {
        if (!source_plan_binary_prepare(ctx,plan->left,hint,defaults) ||
            !source_plan_numeric_prepare(ctx,plan->left,hint,defaults)) return false;
        if (plan->left->type_ready) {plan->type_ready=true;plan->ground_type=plan->left->ground_type;}
        return true;
    }
    if ((source_form(ctx, plan->syntax)==AST_UNARY_NEG || source_form(ctx, plan->syntax)==AST_UNARY_BNOT) && plan->left) {
        if (hint.present && !(source_form(ctx, plan->syntax)==AST_UNARY_NEG ? xr_xir_type_is_number(hint.type) :
            xr_xir_type_is_integer(hint.type))) hint=(SourceExpectedType){0};
        if (!source_plan_binary_prepare(ctx,plan->left,hint,defaults) ||
            !source_plan_numeric_prepare(ctx,plan->left,hint,defaults)) return false;
        if (plan->left->type_ready) {plan->type_ready=true;plan->ground_type=plan->left->ground_type;}
        return true;
    }
    /* Logical and other structural plans own their type and control flow.
     * Only declared arithmetic, bitwise and comparison nodes take an operator recipe. */
    if (source_form(ctx, plan->syntax)<AST_BINARY_ADD || source_form(ctx, plan->syntax)>AST_BINARY_GE) return true;
    if (plan->binary || !plan->left || !plan->right) return true;
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    SourceExpressionPlan *left=plan->left,*right=plan->right;
    /* The expected type of a comparison is Bool and says nothing about its operands. */
    if (source_form(ctx, plan->syntax)>=AST_BINARY_EQ) hint=(SourceExpectedType){0};
    bool left_literal=left->integer.present || left->decimal.node;
    bool right_literal=right->integer.present || right->decimal.node;
    bool shift=source_form(ctx, plan->syntax)==AST_BINARY_LSHIFT || source_form(ctx, plan->syntax)==AST_BINARY_RSHIFT;
    bool literals=source_literal_operand(ctx, left->syntax,0),other=source_literal_operand(ctx, right->syntax,0);
    if (shift) {literals=left_literal;other=right_literal;}
    if (defaults && !hint.present && !left->type_ready && !right->type_ready && literals!=other)
        return true;
    literals=source_literal_operand(ctx, left->syntax,0);
    if (!shift && literals!=source_literal_operand(ctx, right->syntax,0)) {
        /* Literals take the type of the other operand and wait for it here.
         * The expected type would widen the operation itself, not its result. */
        SourceExpressionPlan *typed=literals ? right : left;
        if (source_plan_awaits_check(ctx, typed)) return source_plan_binary_prepare(ctx,typed,hint,defaults);
    }
    SourceExpectedType left_hint=hint,right_hint=hint;
    /* A shift count has its own type; neither the result nor the value gives it one. */
    if (shift) right_hint=(SourceExpectedType){0};
    else if (left->type_ready) right_hint=(SourceExpectedType){true,left->ground_type, false, false};
    if (right->type_ready && !shift) left_hint=(SourceExpectedType){true,right->ground_type, false, false};
    if (!hint.present && !left->type_ready && !right->type_ready && (source_literal_has_decimal(ctx, left) || source_literal_has_decimal(ctx, right)))
        left_hint=right_hint=(SourceExpectedType){defaults,XR_XIR_F64, false, false};
    if (!source_plan_binary_prepare(ctx,left,left_hint,defaults) ||
        !source_plan_numeric_prepare(ctx,left,left_hint,defaults)) return false;
    if (left->type_ready && !shift) right_hint=(SourceExpectedType){true,left->ground_type, false, false};
    /* The value alone gives a shift its type, whatever the count turns out to be. */
    if (left->type_ready && shift) {plan->type_ready=true;plan->ground_type=left->ground_type;}
    if (!source_plan_binary_prepare(ctx,right,right_hint,defaults) ||
        !source_plan_numeric_prepare(ctx,right,right_hint,defaults)) return false;
    if (!left->type_ready || !right->type_ready) return true;
    return source_plan_binary_recipe(ctx,plan,left,right);
}
#include "xxir_source_ground_type.inc.c"
/* Node setup does not keep its temporaries alive during child collection. */
static bool source_plan_collect_header(SourceContext *ctx,SourceNode *node,SourceExpectedType context,
    SourceFunction *body,SourceExpressionPlan *plan) {
    if (source_form(ctx, node)==AST_THIS_EXPR || source_form(ctx, node)==AST_VARIABLE) {
        plan->binding=visible_name(ctx,source_form(ctx, node)==AST_THIS_EXPR ? "this" : source_variable_form(ctx, node).name);
        if (!plan->binding && source_form(ctx, node) == AST_VARIABLE)
            plan->binding = source_builtin_value(ctx, node, source_variable_form(ctx, node).name);
        if (source_name_ready(plan->binding)) {
            SourceNarrowing fact={0,XR_XIR_UNIT};
            if (source_fact_subject(ctx,plan->binding)) {
                plan->read_binding=plan->binding;plan->read_declared=plan->binding->type;
                plan->read_epoch=source_epoch(ctx,ctx->epochs,plan->binding);
                fact=source_current_fact(ctx,plan->binding,&plan->read_epoch);
                plan->read_prefix=plan->read_claims=fact.prefix;
                plan->read_member=fact.member;
            }
            plan->type_ready=true;plan->ground_type=source_refined_type(ctx,plan->binding,fact);
        }
    } else if (source_form(ctx, node)==AST_LITERAL_TRUE || source_form(ctx, node)==AST_LITERAL_FALSE || source_form(ctx, node)==AST_LITERAL_STRING || source_form(ctx, node)==AST_LITERAL_RUNE) {
        plan->type_ready=true;plan->ground_type=source_form(ctx, node)==AST_LITERAL_STRING ? XR_XIR_STRING : source_form(ctx, node)==AST_LITERAL_RUNE ? XR_XIR_RUNE : XR_XIR_BOOL;
    } else if (source_form(ctx, node)==AST_NEW_EXPR && source_new_expr_form(ctx, node).class_name) {
        plan->binding=visible_name(ctx,source_new_expr_form(ctx, node).module_name ?
            source_new_expr_form(ctx, node).module_name : source_new_expr_form(ctx, node).class_name);
        if(!plan->binding && !source_new_expr_form(ctx, node).module_name &&
            source_prelude_class_name(ctx,node,source_new_expr_form(ctx, node).class_name))
            plan->binding=source_prelude_lookup(ctx,source_new_expr_form(ctx, node).class_name);
    } else if (source_form(ctx, node)==AST_CALL_EXPR && source_call_expr_form(ctx, node).callee && source_form(ctx, source_call_expr_form(ctx, node).callee)==AST_VARIABLE) {
        plan->binding=visible_name(ctx,source_variable_form(ctx, source_call_expr_form(ctx, node).callee).name);
        if(!plan->binding && source_prelude_class_name(ctx,node,source_variable_form(ctx, source_call_expr_form(ctx, node).callee).name))
            plan->binding=source_prelude_lookup(ctx,source_variable_form(ctx, source_call_expr_form(ctx, node).callee).name);
        if (plan->binding && plan->binding->kind==SOURCE_FUNCTION && !ctx->generics[plan->binding->index].parameter_count) {
            plan->type_ready=true;plan->ground_type=ctx->functions[plan->binding->index].result;
        }
    }
    if(source_form(ctx, node)==AST_RANGE) {
        if(!source_range_type(ctx,node,&plan->ground_type)) return false;
        plan->type_ready=true;
    }
    if (!plan->type_ready) {
        SourceExpectedType ground;
        if (!source_ground_type(ctx,node,0,&ground)) return false;
        if (ground.present) {plan->type_ready=true;plan->ground_type=ground.type;}
    }
    plan->expected=context;
    plan->entry=body->block_count ? body->current_block : (SourceBlockReference){ctx->function,0};
    plan->state=SOURCE_TERM_UNRESOLVED;
    if (!source_direct_integer(ctx,node,&plan->integer) || !source_direct_decimal(ctx,node,&plan->decimal)) {
        plan->state=SOURCE_TERM_FAILED;return false;
    }
    return true;
}
static SourceExpressionPlan *source_plan_collect_structural(SourceContext *ctx,SourceExpressionPlan *plan,
    SourceExpectedType context,SourceExpressionPlan *parent) {
    SourceNode *node=plan->syntax;
    switch(source_form(ctx, node)) {
    case AST_RANGE: {
        if(ctx->depth>=128) {source_fail(ctx,node,XR_XIR_BUDGET,"range expression depth exhausted");return NULL;}
        SourceExpectedType endpoint={true,XR_XIR_I64,false,false};
        ctx->active_expression=plan;++ctx->depth;
        plan->left=source_plan_collect(ctx,source_range_form(ctx, node).start,endpoint);
        SourceFact *facts=ctx->facts;SourceEpoch *epochs=ctx->epochs;
        if(plan->left && source_planned_effects(ctx,plan->left,0))
            plan->right=source_plan_collect(ctx,source_range_form(ctx, node).end,endpoint);
        ctx->facts=facts;ctx->epochs=epochs;
        --ctx->depth;ctx->active_expression=parent;
        if(!plan->left || !plan->right) return NULL;
        break;
    }
    case AST_ASSIGNMENT: {
        SourceName *binding=visible_name(ctx,source_assignment_form(ctx, node).name);plan->binding=binding;
        SourceExpectedType hint={binding!=NULL,binding?binding->type:XR_XIR_UNIT,false, binding && binding->inferred};
        ctx->active_expression=plan;
        plan->left=source_plan_collect(ctx,source_assignment_form(ctx, node).value,hint);
        ctx->active_expression=parent;
        if (!plan->left) return NULL;
        if (binding && !source_plan_numeric_prepare(ctx,plan->left,hint,true)) return NULL;
        if (binding && plan->left->type_ready) {
            XrXirTypedConversion recipe;
            if (!source_conversion_plan(ctx,node,plan->left->ground_type,hint,&recipe)) return NULL;
            plan->type_ready=true;plan->ground_type=binding->type;
            plan->present_prefix=recipe.kind!=XR_XIR_TYPED_CONVERSION_IDENTITY?0:plan->left->present_prefix;
            if (recipe.kind==XR_XIR_TYPED_CONVERSION_NULLABLE)
                plan->present_prefix=plan->left->present_prefix+1;
        }
        break;
    }
    case AST_UNARY_NEG:case AST_UNARY_BNOT:
        /* Only an operand of literals can still take a type from outside. */
        if (plan->integer.present || plan->decimal.node || !source_literal_operand(ctx, node,0)) break;
        if (ctx->depth>=128) {source_fail(ctx,node,XR_XIR_BUDGET,"expression collection depth exhausted");return NULL;}
        ctx->active_expression=plan;++ctx->depth;
        plan->left=source_plan_collect(ctx,source_unary_form(ctx, node).operand,(SourceExpectedType){0});
        --ctx->depth;ctx->active_expression=parent;
        if (!plan->left) return NULL;
        break;
    case AST_IS_EXPR: {
        /* `is` observes its scrutinee as a plain value; it never stores it. */
        if (ctx->depth>=128) {source_fail(ctx,node,XR_XIR_BUDGET,"expression collection depth exhausted");return NULL;}
        ctx->active_expression=plan;++ctx->depth;
        plan->left=source_plan_collect(ctx,source_is_expr_form(ctx, node).expr,(SourceExpectedType){0});
        --ctx->depth;ctx->active_expression=parent;
        if (!plan->left) return NULL;
        break;
    }
    case AST_FORCE_UNWRAP:case AST_NULLISH_COALESCE:case AST_UNARY_NOT:
    case AST_BINARY_AND:case AST_BINARY_OR: {
        if (ctx->depth>=128) {source_fail(ctx,node,XR_XIR_BUDGET,"expression collection depth exhausted");return NULL;}
        ctx->active_expression=plan;++ctx->depth;
        bool unary=source_form(ctx, node)==AST_FORCE_UNWRAP || source_form(ctx, node)==AST_UNARY_NOT;
        plan->left=source_plan_collect(ctx,unary?source_unary_form(ctx, node).operand:source_binary_form(ctx, node).left,(SourceExpectedType){0});
        if (plan->left && (source_form(ctx, node)==AST_BINARY_AND || source_form(ctx, node)==AST_BINARY_OR)) {
            SourceFact *saved=ctx->facts;SourceEpoch *saved_epochs=ctx->epochs;
            if (source_condition_enter(ctx,plan->left,source_form(ctx, node)==AST_BINARY_AND))
                {
                plan->right=source_plan_collect(ctx,source_binary_form(ctx, node).right,(SourceExpectedType){0});
                if (plan->right && !source_condition_prepare(ctx,plan->right)) plan->right=NULL;
            }
            ctx->facts=saved;ctx->epochs=saved_epochs;
        }
        --ctx->depth;ctx->active_expression=parent;
        if (!plan->left || ((source_form(ctx, node)==AST_BINARY_AND || source_form(ctx, node)==AST_BINARY_OR) && !plan->right)) return NULL;
        if (source_form(ctx, node)==AST_FORCE_UNWRAP && plan->left->type_ready) {
            source_read_forward(plan,plan->left);
            plan->type_ready=true;plan->ground_type=plan->left->ground_type;
            if (plan->read_claims) --plan->read_claims;
            else plan->ground_type=xr_xir_typed_nullable_force_hint(&ctx->types,plan->ground_type);
        }else if (source_form(ctx, node)!=AST_NULLISH_COALESCE && source_form(ctx, node)!=AST_FORCE_UNWRAP) {
            plan->type_ready=true;plan->ground_type=xr_xir_typed_boolean_result_type(source_boolean_operation(source_form(ctx, node)));
        }
        break;
    }
    case AST_MATCH_EXPR:
        if (ctx->depth>=128) {source_fail(ctx,node,XR_XIR_BUDGET,"expression collection depth exhausted");return NULL;}
        ctx->active_expression=plan;++ctx->depth;
        plan->left=source_plan_collect(ctx,source_match_expr_form(ctx, node).expr,(SourceExpectedType){false,XR_XIR_UNIT, false, false});
        bool match_ok=plan->left && source_match_prepare(ctx,plan);
        --ctx->depth;ctx->active_expression=parent;
        if (!match_ok) return NULL;
        break;
    case AST_TERNARY:
        if (ctx->depth>=128) {source_fail(ctx,node,XR_XIR_BUDGET,"expression collection depth exhausted");return NULL;}
        ctx->active_expression=plan;++ctx->depth;
        plan->condition=source_plan_collect(ctx,source_ternary_form(ctx, node).condition,(SourceExpectedType){false,XR_XIR_UNIT, false, false});
        {
            /* Each arm is typed under the facts of its own direction (N-7). */
            SourceFact *entry_facts=ctx->facts;SourceEpoch *entry_epochs=ctx->epochs;
            if (plan->condition && source_condition_enter(ctx,plan->condition,true))
                plan->left=source_plan_collect(ctx,source_ternary_form(ctx, node).true_expr,(SourceExpectedType){false,XR_XIR_UNIT, false, false});
            ctx->facts=entry_facts;ctx->epochs=entry_epochs;
            if (plan->left && source_condition_enter(ctx,plan->condition,false))
                plan->right=source_plan_collect(ctx,source_ternary_form(ctx, node).false_expr,(SourceExpectedType){false,XR_XIR_UNIT, false, false});
            ctx->facts=entry_facts;ctx->epochs=entry_epochs;
        }
        --ctx->depth;ctx->active_expression=parent;
        if (!plan->condition || !plan->left || !plan->right || !source_plan_binary_prepare(ctx,plan,(SourceExpectedType){false,XR_XIR_UNIT, false, false},false)) return NULL;
        break;
    case AST_TRY_EXPR:
        if (source_try_expr_form(ctx, node).mode!=XR_TRY_ASSERT &&
            source_try_expr_form(ctx, node).mode!=XR_TRY_OPTIONAL) {
            source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"try expression mode is not yet supported");return NULL;
        }
        if (ctx->depth>=128) {source_fail(ctx,node,XR_XIR_BUDGET,"try expression depth exhausted");return NULL;}
        ctx->active_expression=plan;++ctx->depth;
        plan->left=source_plan_collect(ctx,source_try_expr_form(ctx, node).operand,
            source_try_expr_form(ctx, node).mode==XR_TRY_OPTIONAL && !source_null_syntax(ctx,source_try_expr_form(ctx, node).operand) ?
                (SourceExpectedType){0} : context);
        --ctx->depth;ctx->active_expression=parent;
        if (!plan->left) return NULL;
        if (source_try_expr_form(ctx, node).mode==XR_TRY_OPTIONAL && context.present &&
            xr_xir_type_is_nullable(&ctx->types,context.type) && !plan->left->type_ready) {
            SourceExpectedType element={true,xr_xir_nullable_element(&ctx->types,context.type),false,false};
            if (!source_plan_binary_prepare(ctx,plan->left,element,false) ||
                !source_plan_numeric_prepare(ctx,plan->left,element,false)) return NULL;
        }
        if (plan->left->type_ready) {
            plan->ground_type=plan->left->ground_type;
            if (source_try_expr_form(ctx, node).mode==XR_TRY_OPTIONAL &&
                !xr_xir_type_is_nullable(&ctx->types,plan->ground_type) &&
                !source_nullable_type(ctx,plan->ground_type,&plan->ground_type)) return NULL;
            plan->type_ready=true;
        }
        break;
    default:break;
    }
    return plan;
}
static SourceExpressionPlan *source_plan_collect(SourceContext *ctx, SourceNode *node, SourceExpectedType context) {
    if (!node || !((ctx)->diagnostic.status == XR_XIR_OK)) return NULL;
    SourceFunction *body=&ctx->bodies[ctx->function];
    if (body->region_sealed || body->expression_count==UINT32_MAX) {
        source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"expression region is not open"); return NULL;
    }
    if (!body->expressions || body->expressions->count==32) {
        SourceExpressionStorage *storage=source_recipe_storage(ctx,1,sizeof(*storage));
        if (!storage) return NULL;
        storage->next=body->expressions;body->expressions=storage;
    }
    SourceExpressionPlan *parent=ctx->active_expression;
    SourceExpressionPlan *plan=&body->expressions->expressions[body->expressions->count++];
    plan->parent=parent && parent->owner==ctx->function ? parent : NULL;
    plan->syntax=node;plan->owner=ctx->function;plan->identity=body->expression_count++;
    if (!source_plan_collect_header(ctx,node,context,body,plan)) return NULL;
    if (source_form(ctx, node)!=AST_GROUPING && (source_form(ctx, node)<AST_BINARY_ADD || source_form(ctx, node)>AST_BINARY_GE))
        return source_plan_collect_structural(ctx,plan,context,parent);
    if (source_form(ctx, node)==AST_GROUPING && (plan->integer.present || plan->decimal.node)) return plan;
    if (ctx->depth>=128) {source_fail(ctx,node,XR_XIR_BUDGET,"expression collection depth exhausted");return NULL;}
    ctx->active_expression=plan;++ctx->depth;
    plan->left=source_plan_collect(ctx,source_form(ctx, node)==AST_GROUPING ? source_grouping_form(ctx, node) : source_binary_form(ctx, node).left,(SourceExpectedType){false,XR_XIR_UNIT, false, false});
    if (plan->left && source_form(ctx, node)!=AST_GROUPING) {
        SourceFact *facts=ctx->facts;SourceEpoch *epochs=ctx->epochs;
        if (source_planned_effects(ctx,plan->left,0))
            plan->right=source_plan_collect(ctx,source_binary_form(ctx, node).right,(SourceExpectedType){false,XR_XIR_UNIT,false, false});
        ctx->facts=facts;ctx->epochs=epochs;
    }
    --ctx->depth;ctx->active_expression=parent;
    if (!plan->left || (source_form(ctx, node)!=AST_GROUPING && !plan->right) || !source_plan_binary_prepare(ctx,plan,(SourceExpectedType){false,XR_XIR_UNIT, false, false},false)) return NULL;
    if (source_form(ctx, node)==AST_GROUPING) source_read_forward(plan,plan->left);
    if (source_form(ctx, node)>=AST_BINARY_EQ && source_form(ctx, node)<=AST_BINARY_GE) {plan->type_ready=true;plan->ground_type=XR_XIR_BOOL;}
    return plan;
}
/* Conversion and observation locals do not span recursive value completion. */
static bool source_plan_complete_finish(SourceContext *ctx,SourceExpressionPlan *plan,
    SourceExpectedType context,bool result,SourceValue *value) {
    SourceNode *node=plan->syntax;
    /* Contextual conversion is emitted below and rewrites the value type. The
     * expression's own checked type stays available for module-storage checks. */
    XrXirType static_type=plan->value.type;
    XrXirTypedConversion checked_conversion={0};
    if (result && plan->conversion_ready) {
        checked_conversion=plan->conversion;
        if (context.present && context.type!=checked_conversion.target)
            result=source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"prepared expression context changed");
    } else if(result && plan->collection_element) {
        const char *reason=NULL;
        XrXirStatus status=source_conversion_check_bound(ctx,node,plan->value.type,plan->collection_expected,false,false,&checked_conversion,&reason);
        if(status==XR_XIR_BAD_TYPE && plan->value.type!=plan->collection_expected.type) {
            /* The complete literal checker receives this actual type once;
             * child failures and resource failures are never deferred. */
            checked_conversion=(XrXirTypedConversion){.source=plan->value.type,.target=plan->value.type};
        } else if(status!=XR_XIR_OK)result=source_fail(ctx,node,status,reason);
    } else if (result) result=source_conversion_plan(ctx,node,plan->value.type,context,&checked_conversion);
    if (result && checked_conversion.kind!=XR_XIR_TYPED_CONVERSION_IDENTITY) {
        if (checked_conversion.kind==XR_XIR_TYPED_CONVERSION_NULLABLE) ++plan->present_prefix;
        else plan->present_prefix=0;
        plan->read_binding=NULL;plan->read_declared=XR_XIR_UNIT;plan->read_prefix=0;plan->read_claims=0;
        plan->read_member=XR_XIR_UNIT;
    }
    result=result && source_initializer_conversion(ctx,node,&checked_conversion,&plan->value) && source_query_expression(ctx,node,plan->value.type);
    if (result && source_root_type(ctx,plan->value.type))
        result = source_root_query_record(ctx,plan->value.id,ctx->query.expression_count - 1,true,false);
    if (result && source_form(ctx, node)==AST_GROUPING && plan->left)
        plan->condition_flow=plan->left->condition_flow;
    if (result && plan->value.type==XR_XIR_BOOL && !plan->condition_flow)
        result=source_condition_capture(ctx,plan);
    if (result) {
        SourceFunction *owner=&ctx->bodies[plan->owner];
        plan->exit=owner->block_count ? owner->current_block : plan->entry;
        plan->state=SOURCE_TERM_GROUND;plan->type_ready=true;plan->ground_type=plan->value.type;
        plan->value.static_type=static_type;*value=plan->value;
    } else plan->state=SOURCE_TERM_FAILED;
    return result;
}
static bool source_plan_complete(SourceContext *ctx, SourceExpressionPlan *plan, SourceValue *value) {
    if (!plan || plan->owner!=ctx->function || ctx->bodies[ctx->function].region_sealed)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"expression plan has no active owner");
    if (plan->state==SOURCE_TERM_GROUND) { *value=plan->value; return true; }
    if (plan->state!=SOURCE_TERM_UNRESOLVED)
        return source_fail(ctx,plan->syntax,XR_XIR_BAD_STRUCTURE,"expression plan cannot be retried");
    SourceNode *node=plan->syntax;
    if (ctx->depth>=128) return source_fail(ctx,node,XR_XIR_BUDGET,"source expression depth exhausted");
    SourceExpectedType context=plan->expected;
    if (plan->read_binding && (source_form(ctx, node)==AST_VARIABLE || source_form(ctx, node)==AST_THIS_EXPR)) {
        uint64_t epoch=source_epoch(ctx,ctx->epochs,plan->read_binding);
        if (ctx->diagnostic.status!=XR_XIR_OK) return false;
        if (plan->read_epoch!=epoch && (plan->read_prefix || plan->read_member)) {
            SourceNarrowing actual=source_current_fact(ctx,plan->read_binding,&epoch);
            if (ctx->diagnostic.status!=XR_XIR_OK) return false;
            if (actual.prefix<plan->read_prefix)
                return source_fail(ctx,node,XR_XIR_BAD_TYPE,"nullable read facts invalidated by an earlier write");
            if (plan->read_member && actual.member!=plan->read_member)
                return source_fail(ctx,node,XR_XIR_BAD_TYPE,"union read facts invalidated by an earlier write");
        }
        plan->read_epoch=epoch;
    }
    SourceExpressionPlan *parent=ctx->active_expression;
    SourceFunction *body=&ctx->bodies[plan->owner];
    SourceTryRegion *region=source_form(ctx, node)==AST_TRY_EXPR ? source_try_region_begin(ctx,node) : NULL;
    if (source_form(ctx, node)==AST_TRY_EXPR && !region) return false;
    plan->entry=body->block_count ? body->current_block : (SourceBlockReference){ctx->function,0};
    plan->state=SOURCE_TERM_CHECKING;ctx->active_expression=plan;++ctx->depth;
    bool result=source_form(ctx, node)==AST_SPREAD_EXPR && plan->call_projection ? source_call_projection_complete(ctx,plan,&plan->value) :
        plan->numeric.kind ? source_hir_literal_emit(ctx,&plan->numeric,&plan->value) :
        (plan->integer.present ? source_integer(ctx,node,&plan->integer,context,&plan->value) : plan->decimal.node ?
        source_decimal(ctx,&plan->decimal,context,&plan->value) : expression_body(ctx,node,context,&plan->value));
    --ctx->depth;ctx->active_expression=parent;
    if (region) body->active_try=region->parent;
    return source_plan_complete_finish(ctx,plan,context,result,value);
}
static bool source_plan_expression(SourceContext *ctx, SourceNode *node, SourceExpectedType context, SourceValue *value) {
    if (!source_request_poll(ctx, node)) return false;
    SourceExpressionPlan *plan=source_plan_collect(ctx,node,context);
    return plan && source_plan_complete(ctx,plan,value);
}
static bool source_collection_expression(SourceContext *ctx,SourceNode *node,SourceExpectedType expected,bool inferred,SourceValue *value) {
    if(!inferred || !expected.present)return source_plan_expression(ctx,node,expected,value);
    if(!source_request_poll(ctx,node))return false;
    SourceExpectedType context=expected;
    SourceNode *root=node;while(root && source_form(ctx, root)==AST_GROUPING)root=source_grouping_form(ctx, root);
    if(root && ((source_form(ctx, root)==AST_ARRAY_LITERAL && !xr_xir_type_is_array(&ctx->types,expected.type)) ||
        (source_form(ctx, root)==AST_MAP_LITERAL && !xr_xir_type_is_map(&ctx->types,expected.type))))context=(SourceExpectedType){0};
    SourceExpectedType ground={0};
    if(!source_ground_type(ctx,node,0,&ground))return false;
    if(ground.present && ground.type!=expected.type) {
        XrXirTypedConversion conversion;const char *reason=NULL;
        XrXirStatus status=source_conversion_check_bound(ctx,node,ground.type,expected,false,false,&conversion,&reason);
        if(status==XR_XIR_BAD_TYPE)context=(SourceExpectedType){0};
        else if(status!=XR_XIR_OK)return source_fail(ctx,node,status,reason);
    }
    SourceExpressionPlan *plan=source_plan_collect(ctx,node,context);
    if(!plan)return false;
    plan->collection_element=true;plan->collection_expected=expected;
    return source_plan_complete(ctx,plan,value);
}

static bool source_plan_discard(SourceContext *ctx,uint32_t first) {
    SourceFunction *body=&ctx->bodies[ctx->function];
    for (SourceExpressionStorage *storage=body->expressions;storage;storage=storage->next) {
        for (uint32_t e=storage->count;e;--e) {
            SourceExpressionPlan *plan=&storage->expressions[e-1];
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            if (plan->identity<first) return true;
            if (plan->owner!=ctx->function || (plan->state!=SOURCE_TERM_GROUND && plan->state!=SOURCE_TERM_DISCARDED))
                return source_fail(ctx,plan->syntax,XR_XIR_BAD_STRUCTURE,"uncompleted expression cannot be discarded");
            plan->state=SOURCE_TERM_DISCARDED;
        }
    }
    return true;
}
