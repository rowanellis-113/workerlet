import { runtimeIntrinsics } from './runtime-intrinsics.js';

const {
  DOMException: DOMExceptionCtor,
  TypeError: TypeErrorCtor,
  RangeError: RangeErrorCtor,
  numberIsFinite,
  objectGetOwnPropertyDescriptor,
  objectDefineProperty,
  domExceptionNameGet,
  domExceptionMessageGet,
  symToStringTag,
  fnCall,
} = runtimeIntrinsics;

// QuickJS-ng provides the DOMException implementation and brand checks, but
// its Web IDL attributes are not enumerable. Web IDL requires interface
// prototype attributes to be enumerable.
for (const name of ['name', 'message', 'code']) {
  const descriptor = objectGetOwnPropertyDescriptor(DOMExceptionCtor.prototype, name);

  if (descriptor) {
    objectDefineProperty(DOMExceptionCtor.prototype, name, {
      ...descriptor,
      enumerable: true,
    });
  }
}

function toWebIdlDouble(value, label) {
  const number = +value;
  if (!numberIsFinite(number)) {
    throw new TypeErrorCtor(`${label} must be a finite number`);
  }
  return number;
}

export class QuotaExceededError extends DOMExceptionCtor {
  #quota;
  #requested;

  static #hasBrand(value) {
    return value !== null && typeof value === 'object' && #quota in value;
  }

  static _capture(value) {
    if (!QuotaExceededError.#hasBrand(value)) {
      return null;
    }
    return {
      message: domExceptionMessageGet ? fnCall.call(domExceptionMessageGet, value) : value.message,
      quota: value.#quota,
      requested: value.#requested,
    };
  }

  constructor(message = '', options = undefined) {
    const text = message === undefined ? '' : `${message}`;
    let quota = null;
    let requested = null;
    if (options !== undefined && options !== null) {
      if (typeof options !== 'object' && typeof options !== 'function') {
        throw new TypeErrorCtor('QuotaExceededError options must be an object');
      }
      const rawQuota = options.quota;
      if (rawQuota !== undefined) {
        quota = toWebIdlDouble(rawQuota, 'QuotaExceededError quota');
      }
      const rawRequested = options.requested;
      if (rawRequested !== undefined) {
        requested = toWebIdlDouble(rawRequested, 'QuotaExceededError requested');
      }
    }
    if (quota !== null && quota < 0) {
      throw new RangeErrorCtor('QuotaExceededError quota must not be negative');
    }
    if (requested !== null && requested < 0) {
      throw new RangeErrorCtor('QuotaExceededError requested must not be negative');
    }
    if (quota !== null && requested !== null && requested < quota) {
      throw new RangeErrorCtor('QuotaExceededError requested must not be less than quota');
    }
    super(text, 'QuotaExceededError');
    this.#quota = quota;
    this.#requested = requested;
  }

  get quota() {
    return this.#quota;
  }

  get requested() {
    return this.#requested;
  }
}

for (const name of ['quota', 'requested']) {
  const descriptor = objectGetOwnPropertyDescriptor(QuotaExceededError.prototype, name);
  if (descriptor) {
    objectDefineProperty(QuotaExceededError.prototype, name, {
      ...descriptor,
      enumerable: true,
    });
  }
}

objectDefineProperty(QuotaExceededError.prototype, symToStringTag, {
  configurable: true,
  value: 'QuotaExceededError',
});

objectDefineProperty(globalThis, 'QuotaExceededError', {
  configurable: true,
  enumerable: false,
  writable: true,
  value: QuotaExceededError,
});

const captureQuota = QuotaExceededError._capture;

export function cloneDomException(source) {
  const record = captureQuota(source);
  if (record === null) {
    return new DOMExceptionCtor(
      fnCall.call(domExceptionMessageGet, source),
      fnCall.call(domExceptionNameGet, source),
    );
  }
  const options = { __proto__: null };
  if (record.quota !== null) options.quota = record.quota;
  if (record.requested !== null) options.requested = record.requested;
  return new QuotaExceededError(record.message, options);
}
