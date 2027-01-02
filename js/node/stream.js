// Lazy .rodata bytecode entrypoint for node:stream, node:stream/promises,
// node:stream/web, and node:stream/consumers (ported from Node.js v24.14.0).

import { buildStreamPrimordials } from './streams/primordials_adapter.js';
import { createStreamInternalShims } from './streams/internal_shim.js';
import { NODE_STREAM_FACTORIES } from './streams/node_core.js';

export function initNodeStreamModules(P, native, globalsState) {
  const primordials = buildStreamPrimordials(P);
  const shims = createStreamInternalShims(P, native, globalsState, primordials);
  const processObj = globalsState.processModule.default;
  const eventsMod = native.getBuiltinModule('node:events');
  const EventEmitter = eventsMod.EventEmitter;

  // Provide TextEncoder on internal/encoding for webstreams adapters.
  shims['internal/encoding'] = {
    TextDecoder: P.TextDecoder,
    TextEncoder: P.TextEncoder,
  };

  const streamWebModule = {
    TextEncoderStream: P.TextEncoderStream,
    TextDecoderStream: P.TextDecoderStream,
    CompressionStream: P.CompressionStream,
    DecompressionStream: P.DecompressionStream,
  };
  for (const k of [
    'ReadableStream',
    'ReadableStreamDefaultReader',
    'ReadableStreamBYOBReader',
    'ReadableStreamBYOBRequest',
    'ReadableByteStreamController',
    'ReadableStreamDefaultController',
    'WritableStream',
    'WritableStreamDefaultWriter',
    'WritableStreamDefaultController',
    'TransformStream',
    'TransformStreamDefaultController',
    'ByteLengthQueuingStrategy',
    'CountQueuingStrategy',
  ]) {
    P.objectDefineProperty(streamWebModule, k, {
      enumerable: true,
      configurable: true,
      get() {
        return P[k];
      },
    });
  }
  streamWebModule.default = streamWebModule;

  const cache = { __proto__: null };

  function nodeRequire(id) {
    if (id in cache) return cache[id].exports;
    if (id in shims) return shims[id];
    if (id === 'buffer') return globalsState.bufferModule;
    if (id === 'events') return EventEmitter;
    if (id === 'stream/web') return streamWebModule;
    if (id === 'string_decoder') return native.getBuiltinModule('node:string_decoder');
    if (id === 'async_hooks') return native.getBuiltinModule('node:async_hooks');
    const factory = NODE_STREAM_FACTORIES[id];
    if (!factory) {
      throw new P.Error(`Unknown internal stream module: ${id}`);
    }
    const mod = { exports: {} };
    cache[id] = mod;
    factory(mod, mod.exports, nodeRequire, processObj, primordials);
    return mod.exports;
  }

  const Stream = nodeRequire('stream');
  const streamPromises = nodeRequire('stream/promises');
  const streamConsumers = nodeRequire('stream/consumers');

  // Build ESM namespace export objects matching Node.js named + default exports.
  const streamModule = {
    default: Stream,
    Stream,
    Readable: Stream.Readable,
    Writable: Stream.Writable,
    Duplex: Stream.Duplex,
    Transform: Stream.Transform,
    PassThrough: Stream.PassThrough,
    duplexPair: Stream.duplexPair,
    finished: Stream.finished,
    pipeline: Stream.pipeline,
    compose: Stream.compose,
    destroy: Stream.destroy,
    addAbortSignal: Stream.addAbortSignal,
    setDefaultHighWaterMark: Stream.setDefaultHighWaterMark,
    getDefaultHighWaterMark: Stream.getDefaultHighWaterMark,
    isErrored: Stream.isErrored,
    isReadable: Stream.isReadable,
    isWritable: Stream.isWritable,
    isDestroyed: Stream.isDestroyed,
    isDisturbed: Stream.isDisturbed,
    promises: streamPromises,
  };

  const streamPromisesModule = {
    default: streamPromises,
    finished: streamPromises.finished,
    pipeline: streamPromises.pipeline,
  };

  const streamConsumersModule = {
    default: streamConsumers,
    arrayBuffer: streamConsumers.arrayBuffer,
    blob: streamConsumers.blob,
    buffer: streamConsumers.buffer,
    json: streamConsumers.json,
    text: streamConsumers.text,
  };

  return {
    __proto__: null,
    'node:stream': streamModule,
    'node:stream/promises': streamPromisesModule,
    'node:stream/web': streamWebModule,
    'node:stream/consumers': streamConsumersModule,
  };
}
