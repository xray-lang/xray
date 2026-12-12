#!/usr/bin/env python3
"""Keep cluster source-only and its transport on general runtime boundaries."""

from __future__ import annotations

import sys
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools" / "stdlibgen"))

from stdlibgen import parse_defs  # noqa: E402


RETIRED_NATIVE_LEAVES = (
    "__start",
    "__stop",
)

RETIRED_NATIVE_FILES = (
    "src/aot/xrt_cluster.c",
    "src/aot/xrt_cluster.h",
    "src/coro/xcluster_blocking_runtime.c",
    "src/coro/xcluster_blocking_runtime.h",
    "src/coro/xcluster_output_queue.c",
    "src/coro/xcluster_output_queue.h",
    "src/coro/xphi_detector.c",
    "src/coro/xphi_detector.h",
    "src/coro/xtopic_registry.c",
    "src/coro/xtopic_registry.h",
    "src/io/xcluster_blocking.c",
    "src/io/xcluster_blocking.h",
    "src/io/xcluster_peer_transport.c",
    "src/io/xcluster_peer_transport.h",
    "stdlib/cluster/cluster.c",
    "stdlib/cluster/cluster.h",
    "stdlib/cluster/cluster_internal.h",
    "stdlib/cluster/cluster_node.c",
)

RETIRED_TRANSPORT_FILES = (
    "src/io/xnet_transport.c",
    "src/io/xnet_transport.h",
)


def repository_sources(*suffixes: str) -> str:
    """Concatenate every C/C++ source the retired surfaces could reappear in."""
    return "\n".join(
        path.read_text(encoding="utf-8")
        for directory in ("src", "include", "stdlib")
        for path in sorted((ROOT / directory).rglob("*"))
        if path.is_file() and path.suffix in suffixes
    )

RETIRED_TRANSPORT_IDENTITIES = (
    "XrIOConn",
    "xr_io_connect",
    "xr_io_connect_tls_with_ctx",
    "xr_io_close",
    "xr_io_listen",
    "xr_io_conn_from_fd",
    "xr_io_conn_take_net_handle",
    "xr_io_conn_read_try",
    "xr_io_conn_write_try",
    "xr_io_set_timeout",
    "xr_io_set_nonblocking",
    "xnet_transport",
)


class ClusterAotBoundaryTests(unittest.TestCase):
    def test_cluster_has_no_native_definition_module(self) -> None:
        cluster_entries = [entry.name for entry in parse_defs(ROOT) if entry.module == "cluster"]
        self.assertEqual([], cluster_entries)

        core_def = (ROOT / "stdlib/defs/core.def").read_text(encoding='utf-8')
        self.assertNotIn("module cluster {", core_def)
        for leaf in RETIRED_NATIVE_LEAVES:
            self.assertNotIn(f"fn {leaf} ", core_def, leaf)

    def test_native_cluster_runtime_is_absent(self) -> None:
        present = [relative for relative in RETIRED_NATIVE_FILES if (ROOT / relative).exists()]
        self.assertEqual([], present)
        # Retirement guards belong to the whole tree: the header that used to be
        # checked is gone, so the prohibition is stated where it could reappear.
        self.assertNotIn("xrt_cluster.h", repository_sources(".c", ".h"))

    def test_retired_transport_facade_is_absent(self) -> None:
        present = [relative for relative in RETIRED_TRANSPORT_FILES if (ROOT / relative).exists()]
        self.assertEqual([], present)

        sources = "\n".join(
            path.read_text(encoding="utf-8")
            for path in sorted((ROOT / "src").rglob("*"))
            if path.suffix in {".c", ".h"}
        )
        for identity in RETIRED_TRANSPORT_IDENTITIES:
            self.assertNotIn(identity, sources, identity)

        provider = (ROOT / "src/io/xnet_provider.c").read_text(encoding="utf-8")
        self.assertIn("xr_socket_listen(", provider)
        self.assertIn("xr_socket_set_nonblocking(", provider)

    def test_build_has_no_cluster_c_exception(self) -> None:
        cmake = (ROOT / "CMakeLists.txt").read_text(encoding='utf-8')

        self.assertNotIn("stdlib/cluster/.*\\\\.c", cmake)

    def test_cluster_source_uses_the_network_feature_group(self) -> None:
        cmake = (ROOT / "CMakeLists.txt").read_text(encoding='utf-8')

        self.assertNotIn("XR_STDLIB_CLUSTER", cmake)
        self.assertIn("stdlib/(net|http|http2|cluster)/[^/]+\\\\.xr$", cmake)

    def test_retired_cluster_aot_service_slot_is_absent(self) -> None:
        sources = repository_sources(".c", ".h")
        self.assertNotIn("XR_AOT_SERVICE_SLOT_CLUSTER", sources)
        self.assertNotIn("xr_aot_runtime_service_", sources)

    def test_cluster_symbols_do_not_claim_an_aot_core_implementation(self) -> None:
        cli = (ROOT / "src/app/cli/xcmd_build.c").read_text(encoding='utf-8')

        self.assertNotIn('strncmp(value, "cluster.", 8)', cli)

    def test_generated_aot_tables_have_no_cluster_dispatch(self) -> None:
        self.assertNotIn("xrt_cluster_", repository_sources(".c", ".h"))

    def test_peer_transport_and_health_are_source_owned(self) -> None:
        cluster_xr = (ROOT / "stdlib/cluster/cluster.xr").read_text(encoding='utf-8')

        self.assertIn("var _phiPeerStates: Array<_PhiPeerState>", cluster_xr)
        self.assertIn("var _peerTransports: Array<_PeerTransportState>", cluster_xr)
        self.assertIn("committed: bool", cluster_xr)
        self.assertIn("endpoint!.ready.trySend(1)", cluster_xr)
        self.assertIn("fn _readPeerFrame(runtimeToken: i64, peerGeneration: i64,", cluster_xr)
        self.assertIn("peer.queuedBytes >= OUTPUT_QUEUE_HIGH_WATERMARK_BYTES", cluster_xr)
        writer = cluster_xr.split("fn _peerWriteLoop(", 1)[1].split("\nfn _drivePeer(", 1)[0]
        self.assertIn("rearm.trySend(1)", writer)
        self.assertIn("Task.yieldNow()", writer)
        self.assertLess(writer.index("rearm.trySend(1)"), writer.index("Task.yieldNow()"))
        self.assertIn("kind == FRAME_CORO_EXIT", cluster_xr)
        self.assertIn("fn _advanceMissedHeartbeat", cluster_xr)
        self.assertIn("var peers = _peerTransportHealthSnapshots(token)", cluster_xr)
        self.assertIn(
            "_enqueueControlFrame(peer.peerGeneration, heartbeat!)", cluster_xr
        )

    def test_lifecycle_has_no_native_leaf(self) -> None:
        cluster_xr = (ROOT / "stdlib/cluster/cluster.xr").read_text(encoding='utf-8')

        referenced = [leaf for leaf in RETIRED_NATIVE_LEAVES if f"{leaf}(" in cluster_xr]
        self.assertEqual([], referenced)

    def test_tls_context_policy_is_source_owned(self) -> None:
        cluster_xr = (ROOT / "stdlib/cluster/cluster.xr").read_text(encoding='utf-8')

        self.assertIn("var _sourceTlsResources: _ClusterTlsResources?", cluster_xr)
        self.assertIn("context!.upgrade", cluster_xr)
        self.assertIn("context!.accept", cluster_xr)

    def test_tls_provider_is_a_general_net_boundary(self) -> None:
        net_xr = (ROOT / "stdlib/net/net.xr").read_text(encoding='utf-8')
        tls_provider = (ROOT / "src/io/xtls_provider.c").read_text(encoding='utf-8')
        tls_conn = tls_provider.split("struct XrTlsConn", 1)[1].split("};", 1)[0]

        self.assertIn("export final class TlsClientContext", net_xr)
        self.assertIn("export final class TlsServerContext", net_xr)
        self.assertIn("requireClientCertificate: bool", net_xr)
        self.assertNotIn("XrTlsContext *ctx", tls_conn)
        self.assertIn("SSL_VERIFY_FAIL_IF_NO_PEER_CERT", tls_provider)

    def test_multicast_provider_is_a_general_net_boundary(self) -> None:
        cluster_xr = (ROOT / "stdlib/cluster/cluster.xr").read_text(encoding='utf-8')
        net_xr = (ROOT / "stdlib/net/net.xr").read_text(encoding='utf-8')
        core_def = (ROOT / "stdlib/defs/core.def").read_text(encoding='utf-8')
        net_provider = (ROOT / "src/io/xnet_provider.c").read_text(encoding='utf-8')

        self.assertIn("net.udpMulticastBind(", cluster_xr)
        self.assertIn("export fn udpMulticastBind(", net_xr)
        self.assertIn("fn __udpMulticastBind {", core_def)
        self.assertIn('aot: "xrt_net_udp_multicast_bind"', core_def)
        # The multicast owner is the general net provider, and it must stay
        # general: cluster names have no business in a net transport.
        self.assertIn("IP_ADD_MEMBERSHIP", net_provider)
        self.assertNotIn("cluster", net_provider)
        self.assertIn("net_udp_multicast_bind_handle", net_provider)

    def test_generation_fences_cover_every_long_lived_source_path(self) -> None:
        cluster_xr = (ROOT / "stdlib/cluster/cluster.xr").read_text(encoding='utf-8')

        self.assertIn("fn _closeTopicSubscriptions(runtimeToken: i64)", cluster_xr)
        self.assertIn("fn _dispatchInboundFrame(runtimeToken: i64,", cluster_xr)
        self.assertIn("fn _deliverTopicForRuntime(runtimeToken: i64,", cluster_xr)
        self.assertIn("fn _broadcastPeersForRuntime(runtimeToken: i64,", cluster_xr)
        # The language spells a named record `struct`, not a `type ... = {}`
        # alias; the fence is about the record's existence, not its spelling.
        self.assertIn("struct _DiscoveryGeneration {", cluster_xr)
        self.assertIn("socket: NetConn?", cluster_xr)
        self.assertIn("fn _installDiscoverySocket(runtimeToken: i64,", cluster_xr)
        self.assertIn("_stopDiscovery(retiredToken)", cluster_xr)
        self.assertNotIn("const _discoveryActiveToken", cluster_xr)

    def test_public_status_surface_contains_only_observable_facts(self) -> None:
        cluster_xr = (ROOT / "stdlib/cluster/cluster.xr").read_text(encoding='utf-8')

        self.assertNotIn("export enum ClusterNodeState", cluster_xr)
        self.assertNotIn("export type ClusterTlsStatus", cluster_xr)
        self.assertNotIn("running: bool", cluster_xr)
        self.assertIn("endpoint: Endpoint?", cluster_xr)
        self.assertNotIn("export class NodeAddress", cluster_xr)
        self.assertIn(
            "export fn parseAddress(addr: string) throws(AddressError) -> Endpoint",
            cluster_xr,
        )
        self.assertIn("export fn join(addr: string) throws(AddressError) -> bool", cluster_xr)
        self.assertIn("Endpoint(host, port), ack!.flags", cluster_xr)
        self.assertIn(
            "_adoptReservedPeer(move conn, token, request!.name, null, request!.flags)",
            cluster_xr,
        )
        self.assertIn("if (port <= 0 || port > 65535)", cluster_xr)
        self.assertIn("if (tlsEnabled && len(certFile) == 0) { return false }", cluster_xr)
        self.assertIn("certFile, keyFile, caFile, !insecure)", cluster_xr)


if __name__ == "__main__":
    unittest.main()
