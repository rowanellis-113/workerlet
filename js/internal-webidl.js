// Internal WebIDL conversion helpers using startup-captured intrinsics so
// application mutations of String.prototype / TypeError cannot interfere.

import { runtimeIntrinsics } from './runtime-intrinsics.js';

const {
  reflectApply,
  TypeError: IntrinsicTypeError,
  stringToWellFormed: strToWellFormed,
} = runtimeIntrinsics;

export function isObject(value) {
  return value !== null && (typeof value === 'object' || typeof value === 'function');
}

export function toDOMString(value) {
  if (typeof value === 'symbol') {
    throw new IntrinsicTypeError('Cannot convert a Symbol value to a string');
  }
  return typeof value === 'string' ? value : `${value}`;
}

export function toUSVString(value) {
  const str = toDOMString(value);
  return strToWellFormed !== null ? reflectApply(strToWellFormed, str, []) : str;
}
