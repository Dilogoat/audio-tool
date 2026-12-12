import { createHash, createHmac, randomBytes, timingSafeEqual } from 'node:crypto';
import fs from 'node:fs';

export class Allowlist {
  #path;
  #stamp = '';
  #emails = new Set();
  constructor(file) {
    this.#path = file;
  }
  // Checked on every request, so removing an address signs that person out.
  has(email) {
    let stat;
    try {
      stat = fs.statSync(this.#path);
    } catch {
      return false;
    }
    const stamp = `${stat.mtimeMs}:${stat.size}:${stat.ino}`;
    if (stamp !== this.#stamp) {
      this.#emails = new Set(
        fs.readFileSync(this.#path, 'utf8').split(/\r?\n/).map((l) => l.replace(/#.*/, '').trim().toLowerCase()).filter(Boolean));
      this.#stamp = stamp;
    }
    return this.#emails.has(email.toLowerCase());
  }
}

const sha256url = (s) => createHash('sha256').update(s).digest('base64url');

// Signs the short-lived cookie that ties a Google callback to the browser that
// started it. The key lives in memory: a restart only voids logins in flight.
const key = randomBytes(32);
export function seal(value) {
  const body = Buffer.from(JSON.stringify(value)).toString('base64url');
  return `${body}.${createHmac('sha256', key).update(body).digest('base64url')}`;
}
export function unseal(sealed) {
  const [body, mac] = String(sealed ?? '').split('.');
  if (!body || !mac) return null;
  const want = createHmac('sha256', key).update(body).digest();
  const got = Buffer.from(mac, 'base64url');
  if (got.length !== want.length || !timingSafeEqual(got, want)) return null;
  const value = JSON.parse(Buffer.from(body, 'base64url').toString());
  return value.exp > Date.now() ? value : null;
}

export function beginLogin(config) {
  const flow = {
    state: randomBytes(24).toString('base64url'),
    nonce: randomBytes(24).toString('base64url'),
    verifier: randomBytes(48).toString('base64url'),
    exp: Date.now() + 10 * 60_000,
  };
  const url = new URL(config.google.authUrl);
  url.search = new URLSearchParams({
    client_id: config.google.clientId,
    redirect_uri: `${config.origin}/auth/google/callback`,
    response_type: 'code',
    scope: 'openid email profile',
    state: flow.state,
    nonce: flow.nonce,
    code_challenge: sha256url(flow.verifier),
    code_challenge_method: 'S256',
    prompt: 'select_account',
  });
  return { url: url.href, cookie: seal(flow) };
}

export class AuthError extends Error {}

export async function finishLogin(config, params, cookie) {
  const flow = unseal(cookie);
  if (!flow || !params.get('state') || params.get('state') !== flow.state) throw new AuthError('expired');
  if (!params.get('code')) throw new AuthError('cancelled');

  const response = await fetch(config.google.tokenUrl, {
    method: 'POST',
    headers: { 'content-type': 'application/x-www-form-urlencoded' },
    body: new URLSearchParams({
      code: params.get('code'),
      client_id: config.google.clientId,
      client_secret: config.google.clientSecret,
      redirect_uri: `${config.origin}/auth/google/callback`,
      grant_type: 'authorization_code',
      code_verifier: flow.verifier,
    }),
    signal: AbortSignal.timeout(15_000),
  });
  if (!response.ok) throw new AuthError('google');
  const { id_token: idToken } = await response.json();
  return checkClaims(decodeClaims(idToken), config.google.clientId, flow.nonce);
}

// The ID token comes straight from Google's token endpoint over TLS, in
// exchange for our client secret. OpenID Connect Core 3.1.3.7 lets that stand
// in for checking its signature; the claims still have to be ours.
function decodeClaims(idToken) {
  try {
    return JSON.parse(Buffer.from(idToken.split('.')[1], 'base64url').toString());
  } catch {
    throw new AuthError('google');
  }
}

export function checkClaims(claims, clientId, nonce, now = Date.now()) {
  const ok = ['https://accounts.google.com', 'accounts.google.com'].includes(claims.iss)
    && claims.aud === clientId && claims.nonce === nonce && claims.exp * 1000 > now;
  if (!ok) throw new AuthError('google');
  if (claims.email_verified !== true || typeof claims.email !== 'string') throw new AuthError('denied');
  return { email: claims.email.toLowerCase(), name: String(claims.name || claims.email) };
}
