export const $ = (id) => document.getElementById(id);

export function el(tag, props = {}, ...children) {
  const node = document.createElement(tag);
  for (const [name, value] of Object.entries(props)) {
    if (name in node) node[name] = value;
    else node.setAttribute(name, value);
  }
  node.append(...children.filter((c) => c != null));
  return node;
}

// Sets a message and shows it; no message hides the element.
export function show(node, message) {
  node.textContent = message ?? '';
  node.hidden = !message;
}

export const megabytes = (bytes) => (bytes < 1048576 ? 'under 1 MB' : `${Math.round(bytes / 1048576)}\u00a0MB`);
export const plural = (n, one) => `${n} ${n === 1 ? one : `${one}s`}`;

export function clock(seconds) {
  const t = Math.max(0, Math.floor(seconds || 0));
  const h = Math.floor(t / 3600);
  const m = Math.floor(t / 60) % 60;
  return `${h ? `${h}:${String(m).padStart(2, '0')}` : m}:${String(t % 60).padStart(2, '0')}`;
}

export class SignedOut extends Error {}

export async function api(path, init) {
  let response;
  try {
    response = await fetch(path, init);
  } catch {
    throw new Error('The server could not be reached. Check your connection.');
  }
  if (response.status === 401) {
    dispatchEvent(new Event('signed-out'));
    throw new SignedOut('You have been signed out. Sign in again.');
  }
  const body = response.status === 204 ? null : await response.json().catch(() => ({}));
  if (!response.ok) throw new Error(body?.error ?? `The server answered ${response.status}.`);
  return body;
}
