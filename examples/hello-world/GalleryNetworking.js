// fetch, XMLHttpRequest, Blob and FileReader against the self-test's own
// server: headers, text decoding (UTF-8 split across reads, other
// charsets), redirects and the response URL, cookies (credentials, app
// Cookie headers, clearCookies), Blob and FormData bodies, Blob responses,
// blob: and data: URLs, errors, abort and timeouts.
//
// rn-gtk-host --module GalleryNetworking --self-test serves the routes and
// passes their base URL as the `server` initial prop; each check shows
// "<name>: ok" or "<name>: FAIL ...".
import React, {useEffect, useState} from 'react';
import {ScrollView, StyleSheet, Text} from 'react-native';
import RCTNetworking from 'react-native/Libraries/Network/RCTNetworking';

export const UTF8_SAMPLE = 'héllo wörld ✓ 😀';
// 3- and 4-byte characters over several 64 KiB reads: some read ends in
// the middle of one.
export const BIG_TEXT = '€'.repeat(60000) + '😀'.repeat(20000) + 'end';

function xhr(method, url, options = {}) {
  return new Promise((resolve, reject) => {
    const x = new XMLHttpRequest();
    x.open(method, url);
    if (options.responseType) x.responseType = options.responseType;
    if (options.timeout) x.timeout = options.timeout;
    if (options.onprogress) x.onprogress = options.onprogress;
    x.onload = () => resolve(x);
    x.onerror = () => reject(new Error('error'));
    x.ontimeout = () => reject(new Error('timeout'));
    x.send(options.body ?? null);
  });
}

function hex(buffer, n = 4) {
  return Array.from(new Uint8Array(buffer).slice(0, n), b =>
    b.toString(16).padStart(2, '0'),
  ).join('');
}

function readDataURL(blob) {
  return new Promise((resolve, reject) => {
    const reader = new FileReader();
    reader.onload = () => resolve(reader.result);
    reader.onerror = () => reject(reader.error);
    reader.readAsDataURL(blob);
  });
}

const expect = (ok, detail) => (ok ? true : detail);

// Run in order: the cookie checks depend on each other.
function checks(s) {
  return [
    [
      'headers',
      async () => {
        const r = await fetch(`${s}/headers`);
        const type = r.headers.get('content-type');
        const multi = r.headers.get('x-multi');
        return expect(type === 'text/plain' && multi === '1, 2', `${type} / ${multi}`);
      },
    ],
    [
      'utf8 text',
      async () => {
        const t = await (await fetch(`${s}/utf8`)).text();
        return expect(t === UTF8_SAMPLE, t);
      },
    ],
    [
      'utf8 json',
      async () => {
        const j = await (await fetch(`${s}/utf8.json`)).json();
        return expect(j.word === 'héllo ✓', JSON.stringify(j));
      },
    ],
    [
      'charset',
      async () => {
        const x = await xhr('GET', `${s}/latin1`);
        const t = await (await fetch(`${s}/latin1`)).text();
        return expect(x.responseText === 'café' && t === 'café', `${x.responseText} / ${t}`);
      },
    ],
    [
      'split utf8',
      async () => {
        let events = 0;
        const x = await xhr('GET', `${s}/big`, {onprogress: () => events++});
        const t = x.responseText;
        return expect(
          t === BIG_TEXT && events > 0,
          `${t.length} chars (want ${BIG_TEXT.length}), ${events} events, U+FFFD at ${t.indexOf('�')}`,
        );
      },
    ],
    [
      'redirect url',
      async () => {
        const r = await fetch(`${s}/redirect`);
        const t = await r.text();
        const x = await xhr('GET', `${s}/redirect`);
        return expect(
          r.url === `${s}/final` && t === 'final' && x.responseURL === `${s}/final`,
          `${r.url} ${t} ${x.responseURL}`,
        );
      },
    ],
    [
      'cookies',
      async () => {
        await fetch(`${s}/set-cookie`);
        const c = await (await fetch(`${s}/echo-cookie`)).text();
        return expect(c.includes('rn_persist=1') && c.includes('rn_session=2'), c);
      },
    ],
    [
      'credentials omit',
      async () => {
        const c = await (await fetch(`${s}/echo-cookie`, {credentials: 'omit'})).text();
        return expect(c === '', c);
      },
    ],
    [
      'app cookie header',
      async () => {
        const c = await (await fetch(`${s}/echo-cookie`, {headers: {Cookie: 'mine=1'}})).text();
        return expect(c.includes('mine=1') && c.includes('rn_session=2'), c);
      },
    ],
    [
      'clear cookies',
      async () => {
        const had = await new Promise(resolve => RCTNetworking.clearCookies(resolve));
        const c = await (await fetch(`${s}/echo-cookie`)).text();
        return expect(had === true && c === '', `${had} ${c}`);
      },
    ],
    [
      'blob body',
      async () => {
        const body = new Blob(['héllo'], {type: 'text/x-test'});
        const t = await (await fetch(`${s}/echo`, {method: 'POST', body})).text();
        return expect(t === 'POST|text/x-test|héllo', t);
      },
    ],
    [
      'string body',
      async () => {
        const x = await xhr('POST', `${s}/echo`, {body: 'hi'});
        return expect(x.responseText === 'POST|text/plain;charset=UTF-8|hi', x.responseText);
      },
    ],
    [
      'arraybuffer body',
      async () => {
        const body = new Uint8Array([104, 105]);
        const t = await (await fetch(`${s}/echo`, {method: 'POST', body})).text();
        return expect(t === 'POST||hi', t);
      },
    ],
    [
      'form data',
      async () => {
        const form = new FormData();
        form.append('a', 'one');
        form.append('f', new Blob(['blobpart'], {type: 'text/plain'}));
        const t = await (await fetch(`${s}/echo`, {method: 'POST', body: form})).text();
        return expect(
          t.includes('multipart/form-data') && t.includes('name="a"') && t.includes('one') &&
            t.includes('name="f"') && t.includes('blobpart'),
          t.slice(0, 200),
        );
      },
    ],
    [
      'blob response',
      async () => {
        const b = await (await fetch(`${s}/green.png`)).blob();
        const bytes = await new Response(b).arrayBuffer();
        return expect(
          b.size > 8 && b.type === 'image/png' && hex(bytes) === '89504e47',
          `${b.size} ${b.type} ${hex(bytes)}`,
        );
      },
    ],
    [
      'arraybuffer xhr',
      async () => {
        const x = await xhr('GET', `${s}/green.png`, {responseType: 'arraybuffer'});
        return expect(hex(x.response, 8) === '89504e470d0a1a0a', hex(x.response, 8));
      },
    ],
    [
      'object url',
      async () => {
        const blob = new Blob(['abcdef']);
        const all = await (await fetch(URL.createObjectURL(blob))).text();
        const part = await (await fetch(URL.createObjectURL(blob.slice(1, 4)))).text();
        return expect(all === 'abcdef' && part === 'bcd', `${all} ${part}`);
      },
    ],
    [
      'data url',
      async () => {
        const t = await (await fetch('data:text/plain;charset=utf-8,h%C3%A9llo')).text();
        return expect(t === 'héllo', t);
      },
    ],
    [
      'file reader',
      async () => {
        const url = await readDataURL(new Blob(['hi']));
        return expect(url === 'data:application/octet-stream;base64,aGk=', url);
      },
    ],
    [
      'status',
      async () => {
        const r = await fetch(`${s}/missing`);
        const t = await r.text();
        return expect(r.status === 404 && !r.ok && t === 'nope', `${r.status} ${t}`);
      },
    ],
    [
      'abort',
      async () => {
        const controller = new AbortController();
        const p = fetch(`${s}/slow`, {signal: controller.signal});
        setTimeout(() => controller.abort(), 100);
        try {
          await p;
          return 'not aborted';
        } catch (e) {
          return expect(e.name === 'AbortError', `${e.name}: ${e.message}`);
        }
      },
    ],
    [
      'timeout',
      async () => {
        try {
          await xhr('GET', `${s}/slow`, {timeout: 200});
          return 'no timeout';
        } catch (e) {
          return expect(e.message === 'timeout', e.message);
        }
      },
    ],
    [
      'network error',
      async () => {
        try {
          await fetch('http://127.0.0.1:1/');
          return 'no error';
        } catch (e) {
          return expect(e instanceof TypeError, `${e.name}: ${e.message}`);
        }
      },
    ],
  ];
}

export default function GalleryNetworking({server}) {
  const [results, setResults] = useState([]);
  useEffect(() => {
    if (!server) return;
    let cancelled = false;
    (async () => {
      for (const [name, run] of checks(server)) {
        let result;
        try {
          result = await run();
        } catch (e) {
          result = `${e.name}: ${e.message}`;
        }
        if (cancelled) return;
        const line = result === true ? `${name}: ok` : `${name}: FAIL ${result}`;
        setResults(r => [...r, line]);
      }
    })();
    return () => {
      cancelled = true;
    };
  }, [server]);
  return (
    <ScrollView style={styles.root}>
      <Text style={styles.title}>Networking</Text>
      {server ? null : <Text>Run with --self-test to serve the checks.</Text>}
      {results.map(line => (
        <Text key={line} style={styles.line}>
          {line}
        </Text>
      ))}
    </ScrollView>
  );
}

const styles = StyleSheet.create({
  root: {flex: 1, backgroundColor: '#F5F5F7', padding: 8},
  title: {fontSize: 18, fontWeight: 'bold', marginBottom: 6},
  line: {fontSize: 12, marginVertical: 1},
});
