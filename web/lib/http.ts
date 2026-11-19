// Requests to the device's API: the session's bearer token, FlatBuffer
// bodies, errors as ApiError (status and the server's short text).

import { kFlatBufferType } from './flatbuffers';
import { session } from './session';

export class ApiError extends Error {
  constructor(
    readonly status: number,
    message: string,
  ) {
    super(message);
  }
}

// Called when the device answers 401 to a request with a token: the
// session expired or the device restarted.
let onSessionLost: () => void = () => {};

export function setSessionLostHandler(handler: () => void): void {
  onSessionLost = handler;
}

export async function request(method: string, path: string, body?: Uint8Array): Promise<Uint8Array> {
  const headers: Record<string, string> = {};
  const token = session.token();
  if (token) {
    headers['Authorization'] = `Bearer ${token}`;
  }
  if (body) {
    headers['Content-Type'] = kFlatBufferType;
  }
  let response: Response;
  try {
    // The FlatBuffers builder returns a view of a plain ArrayBuffer.
    const init = body as Uint8Array<ArrayBuffer> | undefined;
    response = await fetch(path, { method, headers, body: init, cache: 'no-store' });
  } catch {
    throw new ApiError(0, 'The device is not reachable');
  }
  if (!response.ok) {
    const reason = (await response.text()).trim() || response.statusText;
    if (response.status === 401 && token) {
      session.clear();
      onSessionLost();
    }
    throw new ApiError(response.status, reason);
  }
  return new Uint8Array(await response.arrayBuffer());
}
