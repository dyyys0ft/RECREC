const https = require('node:https');
const fs = require('node:fs');
const path = require('node:path');

const args = process.argv.slice(2);
function arg(name, fallback) {
  const index = args.indexOf('--' + name);
  return index >= 0 && args[index + 1] ? args[index + 1] : fallback;
}

const port = Number(arg('port', '9443'));
const keyFile = arg('key');
const certFile = arg('cert');
const modeFile = arg('mode-file');
const objectsDir = arg('objects-dir');
const logFile = arg('log-file');

fs.mkdirSync(objectsDir, { recursive: true });
fs.mkdirSync(path.dirname(logFile), { recursive: true });

function mode() {
  try { return fs.readFileSync(modeFile, 'utf8').trim().toLowerCase(); }
  catch { return 'ok'; }
}

function record(entry) {
  fs.appendFileSync(logFile, JSON.stringify(entry) + '\n');
}

function safeObjectName(urlPath) {
  return decodeURIComponent(urlPath).replace(/^\/+/, '').replace(/[^\w.-]+/g, '_').slice(0, 180);
}

const server = https.createServer({
  key: fs.readFileSync(keyFile),
  cert: fs.readFileSync(certFile)
}, (req, res) => {
  if (req.url === '/__health') {
    res.writeHead(200, { 'content-type': 'application/json' });
    res.end(JSON.stringify({ ok: true, mode: mode() }));
    return;
  }

  const chunks = [];
  req.on('data', (chunk) => chunks.push(chunk));
  req.on('end', () => {
    const body = Buffer.concat(chunks);
    const failed = mode() === 'fail';
    const objectName = safeObjectName(req.url);
    record({
      method: req.method,
      url: req.url,
      bytes: body.length,
      mode: failed ? 'fail' : 'ok',
      time: new Date().toISOString()
    });

    if (req.method === 'PUT' && !failed) {
      fs.writeFileSync(path.join(objectsDir, objectName), body);
      res.writeHead(200, { etag: '"e2e-' + body.length + '"' });
      res.end();
      return;
    }
    if (failed) {
      res.writeHead(500, { 'content-type': 'application/xml' });
      res.end('<?xml version="1.0" encoding="UTF-8"?><Error><Code>InternalError</Code><Message>E2E forced failure</Message></Error>');
      return;
    }
    if (req.method === 'HEAD') {
      res.writeHead(404);
      res.end();
      return;
    }
    res.writeHead(404, { 'content-type': 'text/plain' });
    res.end('not found');
  });
});

server.listen(port, '127.0.0.1', () => {
  console.log('READY ' + port);
});
process.on('SIGTERM', () => server.close(() => process.exit(0)));
process.on('SIGINT', () => server.close(() => process.exit(0)));