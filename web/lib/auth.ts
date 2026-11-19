// The auth module's API (/api/auth/*, schema/auth.fbs). The application's
// UI build generates the TypeScript of schema/auth.fbs (flatc --ts
// --gen-object-api) and maps it to the '@webserver-api' alias.

import { ChangePasswordRequestT } from '@webserver-api/change-password-request';
import { LoginRequestT } from '@webserver-api/login-request';
import { LoginResponse, type LoginResponseT } from '@webserver-api/login-response';

import { byteBuffer, finish } from './flatbuffers';
import { request } from './http';
import { session } from './session';

export type { LoginResponseT };

export function encodeLoginRequest(username: string, password: string): Uint8Array {
  return finish(new LoginRequestT(username, password));
}

export function encodeChangePasswordRequest(current: string, next: string): Uint8Array {
  return finish(new ChangePasswordRequestT(current, next));
}

export function decodeLoginResponse(data: Uint8Array): LoginResponseT {
  return LoginResponse.getRootAsLoginResponse(byteBuffer(data)).unpack();
}

export const auth = {
  // Logs in and keeps the token for the following requests.
  async login(username: string, password: string): Promise<LoginResponseT> {
    const response = decodeLoginResponse(
      await request('POST', '/api/auth/login', encodeLoginRequest(username, password)),
    );
    session.set(String(response.token ?? ''));
    return response;
  },

  async logout(): Promise<void> {
    try {
      await request('POST', '/api/auth/logout');
    } finally {
      session.clear();
    }
  },

  async changePassword(current: string, next: string): Promise<void> {
    await request('POST', '/api/auth/password', encodeChangePasswordRequest(current, next));
  },
};
