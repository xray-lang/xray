fn receiveBatches() {
    const url = "ws://127.0.0.1:" + peerPort.toString() + "/proof"
    const conn = ws.connect(url, WsConnectOptions(5000, 0, 0, 1))
    assert(conn.isOpen())
    for (i in 0..192) {
        const message = conn.recvTimeout(5000)!
        assert(message.error == null && message.binary)
        const bytes = message.data!
        assert(len(bytes) == 1 && bytes[0] == (i as u8))
        if (i % 64 == 0) { assert(conn.ping()) }
    }
    try! conn.close()
}

fn bufferedExtendedFrames() {
    const socket = try! net.dial("127.0.0.1", peerPort)
    // A masked 126-byte payload with key fe000000. Two compactions
    // leave a one-byte text header waiting for the transport.
    var packet = Array<u8>(134)
    packet[0] = 130
    packet[1] = 254
    packet[3] = 126
    packet[4] = 254
    var prefix = Array<u8>()
    for (i in 0..150) {
        packet[8] = i as u8
        prefix.appendFrom(packet[:])
    }
    prefix.push(129)
    const conn = WsConn(socket, true, "", null, 126, prefix)
    for (i in 0..150) {
        const message = conn.recvTimeout(5000)!
        assert(message.error == null && message.binary)
        const bytes = message.data!
        assert(len(bytes) == 126 && bytes[0] == ((i ^ 254) as u8) && bytes[124] == 254)
    }
    assert(conn.ping())
    assert(conn.recvTimeout(5000)!.text()! == "ok")
    assert(len(prefix) == 20101 && prefix[8] == 0 && prefix[20100] == 129)
    try! conn.close()
}
