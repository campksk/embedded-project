import test from 'node:test';
import assert from 'node:assert/strict';
import { rootCertificates } from 'node:tls';
import { mkdtempSync, writeFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import path from 'node:path';
import { secureMqttOptions } from '../src/services/mqttSecurity.js';
import { dashboardAuth } from '../src/services/httpSecurity.js';

test('MQTT TLS validation rejects plaintext and missing credentials/CA', () => {
  const dir = mkdtempSync(path.join(tmpdir(), 'mqtt-ca-'));
  try {
    const cert = path.join(dir, 'root.pem');
    writeFileSync(cert, rootCertificates[0]);
    const config = { mqttBrokerUrl:'mqtts://example.invalid:8883', mqttUsername:'test', mqttPassword:'test-only', mqttCaFile:cert };
    const options = secureMqttOptions(config);
    assert.equal(options.rejectUnauthorized, true);
    assert.equal(options.minVersion, 'TLSv1.2');
    assert.equal(options.servername, 'example.invalid');
    assert.throws(() => secureMqttOptions({...config, mqttBrokerUrl:'mqtt://example.invalid:1883'}));
    assert.throws(() => secureMqttOptions({...config, mqttBrokerUrl:'mqtts://u:p@example.invalid:8883'}));
    assert.throws(() => secureMqttOptions({...config, mqttPassword:''}));
    writeFileSync(cert, 'not a certificate');
    assert.throws(() => secureMqttOptions(config));
  } finally { rmSync(dir, {recursive:true, force:true}); }
});

test('Dashboard access rejects missing or wrong credentials', () => {
  assert.throws(() => dashboardAuth({dashboardUsername:'', dashboardPassword:''}));
  const auth = dashboardAuth({ dashboardUsername:'test', dashboardPassword:'test-only' });
  function invoke(header) {
    let code = 0;
    let passed = false;
    const res = { set(){return this;}, status(n){code=n;return this;}, json(){return this;} };
    auth({headers:{authorization:header}},res,()=>{passed=true;});
    return {code,passed};
  }
  assert.equal(invoke(undefined).code,401);
  assert.equal(invoke('Basic '+Buffer.from('test:wrong').toString('base64')).code,401);
  assert.equal(invoke('Basic '+Buffer.from('test:test-only').toString('base64')).passed,true);
});
