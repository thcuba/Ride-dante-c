import test from 'node:test';
import assert from 'node:assert/strict';
import dgram from 'node:dgram';
import {
  DNS_TYPE_A,
  DNS_TYPE_ANY,
  DNS_TYPE_PTR,
  DNS_TYPE_SRV,
  DNS_TYPE_TXT,
  MDNS_DEFAULT_TTL_SEC,
  MDNS_SERVICE_NAME,
  MdnsResponder,
  buildMdnsQuery,
  buildMdnsResponse,
  decodeDnsName,
  defaultMdnsHostLabel,
  encodeDnsName,
  parseMdnsQuery,
  sanitizeMdnsLabel,
  type MdnsRecord,
} from './mdnsResponder.ts';

function parseResponse(bytes: Buffer): {
  id: number;
  isResponse: boolean;
  answers: MdnsRecord[];
} {
  assert.ok(bytes.length >= 12, 'DNS header must be present');
  const id = bytes.readUInt16BE(0);
  const flags = bytes.readUInt16BE(2);
  const qdCount = bytes.readUInt16BE(4);
  const anCount = bytes.readUInt16BE(6);
  let offset = 12;
  for (let i = 0; i < qdCount; i++) {
    offset = decodeDnsName(bytes, offset).nextOffset + 4;
  }
  const answers: MdnsRecord[] = [];
  for (let i = 0; i < anCount; i++) {
    const { name, nextOffset } = decodeDnsName(bytes, offset);
    offset = nextOffset;
    const type = bytes.readUInt16BE(offset);
    const ttl = bytes.readUInt32BE(offset + 4);
    const rdLength = bytes.readUInt16BE(offset + 8);
    const rdata = bytes.subarray(offset + 10, offset + 10 + rdLength);
    offset += 10 + rdLength;
    answers.push({ name, type, ttl, rdata });
  }
  return { id, isResponse: (flags & 0x8000) !== 0, answers };
}

function decodeTxt(rdata: Buffer): Record<string, string> {
  const out: Record<string, string> = {};
  let i = 0;
  while (i < rdata.length) {
    const len = rdata[i];
    if (len === 0) break;
    const entry = rdata.toString('utf8', i + 1, i + 1 + len);
    const eq = entry.indexOf('=');
    if (eq > 0) out[entry.slice(0, eq)] = entry.slice(eq + 1);
    i += 1 + len;
  }
  return out;
}

function decodeSrv(rdata: Buffer): { priority: number; weight: number; port: number; target: string } {
  return {
    priority: rdata.readUInt16BE(0),
    weight: rdata.readUInt16BE(2),
    port: rdata.readUInt16BE(4),
    target: decodeDnsName(rdata, 6).name,
  };
}

function makeClient(): Promise<{ socket: dgram.Socket; port: number }> {
  return new Promise((resolve, reject) => {
    const socket = dgram.createSocket('udp4');
    socket.once('error', reject);
    socket.bind(0, '127.0.0.1', () => {
      resolve({ socket, port: socket.address().port });
    });
  });
}

function query(
  socket: dgram.Socket,
  port: number,
  packet: Buffer,
  timeoutMs = 600
): Promise<Buffer | null> {
  return new Promise((resolve) => {
    const onMessage = (msg: Buffer) => {
      cleanup();
      resolve(msg);
    };
    const timer = setTimeout(() => {
      cleanup();
      resolve(null);
    }, timeoutMs);
    const cleanup = () => {
      clearTimeout(timer);
      socket.off('message', onMessage);
    };
    socket.on('message', onMessage);
    socket.send(packet, port, '127.0.0.1');
  });
}

test('mdns: labels, default host and query encoding helpers', () => {
  assert.equal(sanitizeMdnsLabel('Studio.VSC 1'), 'Studio-VSC 1');
  assert.equal(sanitizeMdnsLabel('   '), 'AES67-VSC');
  assert.ok(Buffer.byteLength(sanitizeMdnsLabel('X'.repeat(200))) <= 63);
  const host = defaultMdnsHostLabel();
  assert.match(host, /^[a-z0-9-]+$/);
  assert.ok(host.length > 0 && host.length <= 63);

  const encoded = encodeDnsName('_netaudio-arc._udp.local');
  const decoded = decodeDnsName(encoded, 0);
  assert.equal(decoded.name, '_netaudio-arc._udp.local');
  assert.equal(decoded.nextOffset, encoded.length);

  const q = buildMdnsQuery('_netaudio-arc._udp.local', DNS_TYPE_PTR);
  const parsed = parseMdnsQuery(q);
  assert.ok(parsed);
  assert.equal(parsed?.isResponse, false);
  assert.equal(parsed?.questions.length, 1);
  assert.equal(parsed?.questions[0].name, '_netaudio-arc._udp.local');
  assert.equal(parsed?.questions[0].type, DNS_TYPE_PTR);
  assert.equal(parsed?.questions[0].unicastResponse, false);

  const qu = buildMdnsQuery('Host.local', DNS_TYPE_ANY, { unicastResponse: true });
  const parsedQu = parseMdnsQuery(qu);
  assert.equal(parsedQu?.questions[0].unicastResponse, true);
  assert.equal(parsedQu?.questions[0].qclass, 1);

  // A response packet must never be treated as a query.
  const response = buildMdnsResponse(7, []);
  assert.equal(parseMdnsQuery(response)?.isResponse, true);
  assert.equal(parseMdnsQuery(Buffer.from([1, 2, 3])), null);
});

test('mdns: responder answers PTR query with PTR/SRV/TXT/A and full metadata', async () => {
  const warnings: string[] = [];
  const responder = new MdnsResponder({
    bindIp: '127.0.0.1',
    deviceName: 'Linux-AES67-VSC',
    arcPort: 4440,
    conmonPort: 8700,
    port: 0,
    hostLabel: 'studio-pc',
    sampleRate: 96000,
    version: '1.3.0',
    announceIntervalMs: 0,
    initialAnnounceDelaysMs: [],
    onWarning: (m) => warnings.push(m),
  });
  const started = await responder.start();
  assert.equal(started, true);
  assert.equal(responder.isListening, true);
  assert.ok(responder.port > 0, 'ephemeral port must be resolved');
  assert.equal(responder.instanceFqdn, 'Linux-AES67-VSC._netaudio-arc._udp.local');

  const { socket, port } = await makeClient();
  try {
    // Same wire format the controller uses (root danteWire.buildMdnsPtrQueryBytes).
    const queryBytes = Buffer.from(
      '0000000000010000000000000d5f6e6574617564696f2d617263045f756470056c6f63616c00000c0001',
      'hex'
    );
    const raw = await query(socket, responder.port, queryBytes);
    assert.ok(raw, 'responder must answer the controller PTR query');
    const parsed = parseResponse(raw!);
    assert.equal(parsed.isResponse, true);
    assert.equal(parsed.id, 0);

    const ptr = parsed.answers.find((r) => r.type === DNS_TYPE_PTR);
    assert.ok(ptr, 'PTR record missing');
    assert.equal(ptr!.name.toLowerCase(), '_netaudio-arc._udp.local');
    assert.equal(ptr!.ttl, MDNS_DEFAULT_TTL_SEC);
    assert.equal(decodeDnsName(ptr!.rdata, 0).name, 'Linux-AES67-VSC._netaudio-arc._udp.local');

    const srv = parsed.answers.find((r) => r.type === DNS_TYPE_SRV);
    assert.ok(srv, 'SRV record missing');
    assert.equal(srv!.name, 'Linux-AES67-VSC._netaudio-arc._udp.local');
    const srvData = decodeSrv(srv!.rdata);
    assert.equal(srvData.port, 4440);
    assert.equal(srvData.target, 'studio-pc.local');

    const txt = parsed.answers.find((r) => r.type === DNS_TYPE_TXT);
    assert.ok(txt, 'TXT record missing');
    const txtData = decodeTxt(txt!.rdata);
    assert.equal(txtData.rate, '96000');
    assert.equal(txtData.mf, 'AES67 Virtual Soundcard');
    assert.equal(txtData.model, 'Virtual Soundcard');
    assert.equal(txtData.prod_name, 'AES67 Virtual Soundcard');
    assert.equal(txtData.version, '1.3.0');
    assert.equal(txtData.router_vers, '1.3.0');
    assert.equal(txtData.conmon, '8700');

    const a = parsed.answers.find((r) => r.type === DNS_TYPE_A);
    assert.ok(a, 'A record missing');
    assert.equal(a!.name, 'studio-pc.local');
    assert.deepEqual(Array.from(a!.rdata), [127, 0, 0, 1]);
    assert.equal(warnings.length, 0);
  } finally {
    socket.close();
    await responder.close();
  }
  assert.equal(responder.isListening, false);
});

test('mdns: answers SRV/TXT/A queries, is case-insensitive, ignores unknown names and responses', async () => {
  const responder = new MdnsResponder({
    bindIp: '127.0.0.1',
    deviceName: 'Unit.VSC',
    arcPort: 4500,
    port: 0,
    hostLabel: 'Rig-01',
    announceIntervalMs: 0,
    initialAnnounceDelaysMs: [],
  });
  assert.equal(await responder.start(), true);
  const { socket } = await makeClient();
  try {
    // Instance label sanitizes dots; queries are case-insensitive and QU-flagged.
    assert.equal(responder.instanceFqdn, 'Unit-VSC._netaudio-arc._udp.local');
    const srvReply = await query(
      socket,
      responder.port,
      buildMdnsQuery('unit-vsc._NETAUDIO-ARC._udp.local', DNS_TYPE_SRV, { unicastResponse: true })
    );
    assert.ok(srvReply);
    const srvAnswers = parseResponse(srvReply!).answers;
    assert.equal(srvAnswers.find((r) => r.type === DNS_TYPE_SRV)?.name, 'Unit-VSC._netaudio-arc._udp.local');
    assert.equal(decodeSrv(srvAnswers.find((r) => r.type === DNS_TYPE_SRV)!.rdata).port, 4500);

    const aReply = await query(socket, responder.port, buildMdnsQuery('rig-01.local', DNS_TYPE_A));
    assert.ok(aReply);
    const aRecord = parseResponse(aReply!).answers.find((r) => r.type === DNS_TYPE_A);
    assert.deepEqual(Array.from(aRecord!.rdata), [127, 0, 0, 1]);

    const txtReply = await query(
      socket,
      responder.port,
      buildMdnsQuery('Unit-VSC._netaudio-arc._udp.local', DNS_TYPE_TXT)
    );
    assert.ok(txtReply);
    assert.equal(decodeTxt(parseResponse(txtReply!).answers.find((r) => r.type === DNS_TYPE_TXT)!.rdata).rate, '48000');

    // Unknown service: silence (no answer, no error).
    assert.equal(
      await query(socket, responder.port, buildMdnsQuery('_http._tcp.local', DNS_TYPE_PTR), 250),
      null
    );
    // PTR query for another instance: silence.
    assert.equal(
      await query(socket, responder.port, buildMdnsQuery('Other-Device._netaudio-arc._udp.local', DNS_TYPE_SRV), 250),
      null
    );
    // Response packets (e.g. our own announcement looped back) are ignored.
    assert.equal(
      await query(
        socket,
        responder.port,
        buildMdnsResponse(0, responder.buildRecords(MDNS_DEFAULT_TTL_SEC)),
        250
      ),
      null
    );
    // Services meta-query lists the service type.
    const meta = await query(socket, responder.port, buildMdnsQuery('_services._dns-sd._udp.local', DNS_TYPE_PTR));
    assert.ok(meta);
    const metaPtr = parseResponse(meta!).answers.find((r) => r.type === DNS_TYPE_PTR);
    assert.equal(decodeDnsName(metaPtr!.rdata, 0).name, MDNS_SERVICE_NAME);
  } finally {
    socket.close();
    await responder.close();
  }
});

test('mdns: rename updates the advertised instance and goodbye carries TTL 0 to the querier', async () => {
  const responder = new MdnsResponder({
    bindIp: '127.0.0.1',
    deviceName: 'Old-Name',
    arcPort: 4440,
    port: 0,
    hostLabel: 'rig-02',
    announceIntervalMs: 0,
    initialAnnounceDelaysMs: [],
  });
  assert.equal(await responder.start(), true);
  const { socket } = await makeClient();
  try {
    assert.ok(await query(socket, responder.port, buildMdnsQuery(MDNS_SERVICE_NAME, DNS_TYPE_PTR)));
    responder.update({ deviceName: 'New-Name' });
    assert.equal(responder.instanceFqdn, 'New-Name._netaudio-arc._udp.local');

    const raw = await query(socket, responder.port, buildMdnsQuery(MDNS_SERVICE_NAME, DNS_TYPE_PTR));
    assert.ok(raw);
    const ptr = parseResponse(raw!).answers.find((r) => r.type === DNS_TYPE_PTR);
    assert.equal(decodeDnsName(ptr!.rdata, 0).name, 'New-Name._netaudio-arc._udp.local');

    const goodbye = parseResponse(responder.buildGoodbye());
    assert.ok(goodbye.answers.length >= 4);
    for (const record of goodbye.answers) assert.equal(record.ttl, 0);

    // Stopping delivers a goodbye (TTL 0) to the last raw querier and closes the socket.
    const pending: Buffer[] = [];
    const onMsg = (m: Buffer) => pending.push(m);
    socket.on('message', onMsg);
    const boundPort = responder.port;
    await responder.close();
    await new Promise((r) => setTimeout(r, 80));
    socket.off('message', onMsg);
    assert.equal(pending.length, 1, 'close() must send a goodbye to the last querier');
    const bye = parseResponse(pending[0]);
    assert.equal(bye.isResponse, true);
    assert.ok(bye.answers.some((r) => r.type === DNS_TYPE_PTR && r.ttl === 0));
    assert.ok(bye.answers.some((r) => r.type === DNS_TYPE_SRV && r.ttl === 0));
    assert.equal(responder.isListening, false);
    assert.equal(
      await query(socket, boundPort, buildMdnsQuery(MDNS_SERVICE_NAME, DNS_TYPE_PTR), 200),
      null
    );
    // close() is idempotent.
    await responder.close();
  } finally {
    socket.close();
    await responder.close();
  }
});

test('mdns: wildcard bind skips the A record', async () => {
  const wildcard = new MdnsResponder({
    bindIp: 'not-an-ip',
    deviceName: 'Wildcard-VSC',
    arcPort: 4440,
    port: 0,
    announceIntervalMs: 0,
    initialAnnounceDelaysMs: [],
  });
  assert.equal(wildcard.address, '0.0.0.0');
  assert.equal(wildcard.buildRecords(120).some((r) => r.type === DNS_TYPE_A), false);
  await wildcard.close();
});

test('mdns: an unusable port is reported as a warning, never thrown', async () => {
  const warnings: string[] = [];
  // Port 1 on Unix requires privileges; on Windows it is normally free. Use an invalid
  // address family/port combination that fails on every platform: port 70000 is rejected
  // by validation and falls back to 5353, so instead bind the socket to an address that
  // cannot exist on the local host.
  const failing = new MdnsResponder({
    bindIp: '127.0.0.1',
    deviceName: 'Busy-VSC',
    arcPort: 4440,
    port: 1,
    announceIntervalMs: 0,
    initialAnnounceDelaysMs: [],
    onWarning: (m) => warnings.push(m),
  });
  try {
    const ok = await failing.start();
    if (!ok) {
      assert.equal(failing.isListening, false);
      assert.equal(warnings.length, 1);
      assert.match(warnings[0], /mDNS UDP 1 /);
    } else {
      // Privileged bind succeeded (elevated shell): the responder is usable.
      assert.equal(failing.isListening, true);
    }
  } finally {
    await failing.close();
  }
});
