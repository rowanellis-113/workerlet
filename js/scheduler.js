import core from 'tjs:internal/core';
import { runtimeIntrinsics } from './runtime-intrinsics.js';

const {
  Promise: intrinsicPromise,
  promiseReject: intrinsicPromiseReject,
  TypeError: TypeErrorCtor,
  Number: NumberCtor,
  numberIsNaN,
  numberIsFinite,
  mathTrunc,
  objectGetOwnPropertyDescriptor,
  objectFreeze,
  objectAssign,
  objectCreate,
  objectDefineProperty,
  objectDefineProperties,
  symToStringTag,
  fnCall,
} = runtimeIntrinsics;

const intrinsicSetTimeout = core.setTimeout;
const intrinsicClearTimeout = core.clearTimeout;
const intrinsicInTopLevelEval = core.workerletInTopLevelEval;
const abortSignalAbortedGet = objectGetOwnPropertyDescriptor(AbortSignal.prototype, 'aborted').get;
const abortSignalReasonGet = objectGetOwnPropertyDescriptor(AbortSignal.prototype, 'reason').get;
const eventTargetAddListener = EventTarget.prototype.addEventListener;
const eventTargetRemoveListener = EventTarget.prototype.removeEventListener;
const abortOnceListenerOptions = objectFreeze(objectAssign(objectCreate(null), { once: true }));

let schedulerObject;

class Scheduler {
  constructor() {
    throw new TypeErrorCtor('Illegal constructor');
  }

  wait(delay = 0, options = undefined) {
    let ms = 0;
    let signal;
    let aborted = false;
    try {
      if (this !== schedulerObject) {
        throw new TypeErrorCtor('Illegal invocation');
      }
      if (delay !== undefined) {
        const num = NumberCtor(delay);
        if (numberIsNaN(num) || num <= 0) {
          ms = 0;
        } else if (!numberIsFinite(num) || num >= NumberCtor.MAX_SAFE_INTEGER) {
          ms = NumberCtor.MAX_SAFE_INTEGER;
        } else {
          ms = mathTrunc(num);
        }
      }
      if (
        options !== undefined &&
        options !== null &&
        typeof options !== 'object' &&
        typeof options !== 'function'
      ) {
        throw new TypeErrorCtor(
          "Failed to execute 'wait' on 'Scheduler': parameter 2 ('options') is not an object.",
        );
      }
      signal = options != null ? options.signal : undefined;
      if (signal !== undefined) {
        if (typeof signal !== 'object' || signal === null) {
          throw new TypeErrorCtor(
            "Failed to execute 'wait' on 'Scheduler': Failed to read the 'signal' property from 'SchedulerWaitOptions': Failed to convert value to 'AbortSignal'.",
          );
        }
        aborted = fnCall.call(abortSignalAbortedGet, signal);
      }
      if (typeof intrinsicInTopLevelEval === 'function' && intrinsicInTopLevelEval()) {
        throw new TypeErrorCtor(
          'WORKERLET_TOP_LEVEL_IO_DENIED: Timers are not allowed during top-level module evaluation',
        );
      }
      if (aborted) {
        return intrinsicPromiseReject(fnCall.call(abortSignalReasonGet, signal));
      }
    } catch (error) {
      return intrinsicPromiseReject(error);
    }

    return new intrinsicPromise((resolve, reject) => {
      let onAbort = null;
      const timerId = intrinsicSetTimeout(() => {
        if (onAbort !== null) {
          fnCall.call(eventTargetRemoveListener, signal, 'abort', onAbort);
        }
        resolve(undefined);
      }, ms);
      if (signal !== undefined) {
        onAbort = () => {
          intrinsicClearTimeout(timerId);
          reject(fnCall.call(abortSignalReasonGet, signal));
        };
        fnCall.call(eventTargetAddListener, signal, 'abort', onAbort, abortOnceListenerOptions);
      }
    });
  }
}

objectDefineProperty(Scheduler.prototype, symToStringTag, {
  configurable: true,
  enumerable: false,
  writable: false,
  value: 'Scheduler',
});

schedulerObject = objectFreeze(objectCreate(Scheduler.prototype));

objectDefineProperties(globalThis, {
  Scheduler: {
    configurable: true,
    enumerable: false,
    writable: true,
    value: Scheduler,
  },
  scheduler: {
    configurable: true,
    enumerable: true,
    writable: true,
    value: schedulerObject,
  },
});

export { Scheduler, schedulerObject as scheduler };
