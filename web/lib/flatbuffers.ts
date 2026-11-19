// FlatBuffers helpers for API payloads: encoding an object-API value and
// the media type the server expects (webserver::kFlatBufferType).

import * as flatbuffers from 'flatbuffers';

export const kFlatBufferType = 'application/x-flatbuffers';

// What flatc --gen-object-api generates for a table (the ...T classes).
export interface Packable {
  pack(builder: flatbuffers.Builder): flatbuffers.Offset;
}

export function finish(object: Packable): Uint8Array {
  const builder = new flatbuffers.Builder(256);
  builder.finish(object.pack(builder));
  return builder.asUint8Array();
}

// A FlatBuffers string field as text (the object API yields string or bytes).
export function text(value: string | Uint8Array | null): string {
  if (value === null) {
    return '';
  }
  return typeof value === 'string' ? value : new TextDecoder().decode(value);
}

export function byteBuffer(data: Uint8Array): flatbuffers.ByteBuffer {
  return new flatbuffers.ByteBuffer(data);
}
