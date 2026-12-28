// Startup-captured primordials adapter for ported Node.js v24.14.0 streams
// (PROTO-ISO-01). Built exclusively from P captured before user code executes.

export function buildStreamPrimordials(P) {
  const {
    Object: ObjectCtor,
    Function: FunctionCtor,
    Array: ArrayCtor,
    String: StringCtor,
    Number: NumberCtor,
    Boolean: BooleanCtor,
    Symbol: SymbolCtor,
    Error: ErrorCtor,
    TypeError: TypeErrorCtor,
    Promise: PromiseCtor,
    Set: SetCtor,
    Uint8Array: Uint8ArrayCtor,
    Reflect: ReflectObj,
    uncurry,
  } = P;

  const setAdd = P.setAdd;
  const setDelete = P.setDelete;
  const setHas = P.setHas;
  const setClear = uncurry(SetCtor.prototype.clear);
  const setValues = uncurry(SetCtor.prototype.values);
  const setSizeGet = P.setSizeGet;
  const promiseThen = P.promiseThen;
  const promiseResolve = P.promiseResolve;
  const promiseReject = P.promiseReject;
  const promiseAll = PromiseCtor.all.bind(PromiseCtor);
  const promiseFinally = uncurry(PromiseCtor.prototype.finally);

  // Prototype-pollution-safe Set subclass matching Node's SafeSet.
  class SafeSet extends SetCtor {
    add(v) {
      return setAdd(this, v);
    }
    delete(v) {
      return setDelete(this, v);
    }
    has(v) {
      return setHas(this, v);
    }
    clear() {
      return setClear(this);
    }
    values() {
      return setValues(this);
    }
    get size() {
      return setSizeGet(this);
    }
  }

  function SafePromiseAll(promises, mapFn) {
    if (typeof mapFn === 'function') {
      const mapped = [];
      for (let i = 0; i < promises.length; i++) {
        P.arrayPush(mapped, mapFn(promises[i], i));
      }
      return promiseAll(mapped);
    }
    return promiseAll(promises);
  }

  function SafePromisePrototypeFinally(promise, onFinally) {
    return promiseFinally(promise, onFinally);
  }

  function PromiseWithResolvers() {
    let resolve;
    let reject;
    const promise = new PromiseCtor((res, rej) => {
      resolve = res;
      reject = rej;
    });
    return { promise, resolve, reject };
  }

  const FunctionPrototypeCall = uncurry(FunctionCtor.prototype.call);

  return {
    __proto__: null,
    ArrayIsArray: P.arrayIsArray,
    ArrayPrototypeFilter: P.arrayFilter,
    ArrayPrototypeIndexOf: P.arrayIndexOf,
    ArrayPrototypeMap: P.arrayMap,
    ArrayPrototypePop: P.arrayPop,
    ArrayPrototypePush: P.arrayPush,
    ArrayPrototypeSlice: P.arraySlice,
    Boolean: BooleanCtor,
    Error: ErrorCtor,
    FunctionPrototypeCall,
    FunctionPrototypeSymbolHasInstance: P.fnHasInstance,
    JSONParse: P.jsonParse,
    MathFloor: P.mathFloor,
    Number: NumberCtor,
    NumberIsInteger: P.numberIsInteger,
    NumberIsNaN: P.numberIsNaN,
    NumberParseInt: P.numberParseInt,
    ObjectDefineProperties: P.objectDefineProperties,
    ObjectDefineProperty: P.objectDefineProperty,
    ObjectEntries: P.objectEntries,
    ObjectGetOwnPropertyDescriptor: P.objectGetOwnPropertyDescriptor,
    ObjectHasOwn: ObjectCtor.hasOwn,
    ObjectKeys: P.objectKeys,
    ObjectSetPrototypeOf: P.objectSetPrototypeOf,
    Promise: PromiseCtor,
    PromisePrototypeThen: promiseThen,
    PromiseReject: promiseReject,
    PromiseResolve: promiseResolve,
    PromiseWithResolvers,
    ReflectApply: P.reflectApply,
    ReflectOwnKeys: P.reflectOwnKeys,
    SafePromiseAll,
    SafePromisePrototypeFinally,
    SafeSet,
    StringPrototypeToLowerCase: P.stringToLowerCase,
    Symbol: SymbolCtor,
    SymbolAsyncDispose: SymbolCtor.asyncDispose || SymbolCtor.for('nodejs.asyncDispose'),
    SymbolAsyncIterator: SymbolCtor.asyncIterator,
    SymbolDispose: SymbolCtor.dispose || SymbolCtor.for('nodejs.dispose'),
    SymbolFor: SymbolCtor.for,
    SymbolHasInstance: SymbolCtor.hasInstance,
    SymbolIterator: SymbolCtor.iterator,
    SymbolSpecies: SymbolCtor.species,
    TypeError: TypeErrorCtor,
    TypedArrayPrototypeGetBuffer: P.typedArrayBufferGet,
    TypedArrayPrototypeGetByteLength: P.typedArrayByteLengthGet,
    TypedArrayPrototypeGetByteOffset: P.typedArrayByteOffsetGet,
    TypedArrayPrototypeSet: P.typedArraySet,
    Uint8Array: Uint8ArrayCtor,
    // Extra helpers used by webstreams adapters
    ArrayBufferPrototypeSlice: uncurry(P.ArrayBuffer.prototype.slice),
    DataView: P.DataView,
    DataViewPrototypeGetBuffer: P.dataViewBufferGet,
    DataViewPrototypeGetByteLength: P.dataViewByteLengthGet,
    DataViewPrototypeGetByteOffset: P.dataViewByteOffsetGet,
    ObjectPrototypeToString: P.objectToString,
    RangeError: P.RangeError,
    SafeArrayIterator: null,
    Uint8ArrayCtor,
    ObjectCtor,
    ArrayCtor,
    StringCtor,
    ReflectObj,
  };
}
