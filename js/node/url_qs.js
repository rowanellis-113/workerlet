// workerlet node:url and node:querystring implementations (PROTO-ISO-01).

import { createLegacyUrl } from './url_legacy.js';

export function initNodeUrlModules(P, _native, globalsState) {
  const {
    URL: URLCtor,
    URLSearchParams: URLSearchParamsCtor,
    TypeError: TypeErrorCtor,
    objectCreate,
    objectKeys,
    arrayIsArray,
    arrayPush,
    arrayJoin,
    stringSlice,
    stringSplit,
    stringIndexOf,
    stringStartsWith,
    stringReplace,
    createNodeError,
  } = P;

  // ---- node:querystring ----
  const intrinsicEncodeURIComponent = P.encodeURIComponent;
  const intrinsicDecodeURIComponent = P.decodeURIComponent;

  const HEX_CHARS = '0123456789ABCDEF';
  function pctByte(b) {
    return '%' + HEX_CHARS[(b >> 4) & 0xf] + HEX_CHARS[b & 0xf];
  }
  function isQsNoEscape(c) {
    return (
      (c >= 0x30 && c <= 0x39) ||
      (c >= 0x41 && c <= 0x5a) ||
      (c >= 0x61 && c <= 0x7a) ||
      c === 0x21 ||
      (c >= 0x27 && c <= 0x2a) ||
      c === 0x2d ||
      c === 0x2e ||
      c === 0x5f ||
      c === 0x7e
    );
  }
  function qsEscape(str) {
    if (typeof str !== 'string') {
      if (typeof str === 'object') str = P.String(str);
      else str = `${str}`;
    }
    let out = '';
    let lastPos = 0;
    const len = str.length;
    for (let i = 0; i < len; ++i) {
      let c = P.stringCharCodeAt(str, i);
      if (c < 0x80) {
        if (isQsNoEscape(c)) continue;
        if (lastPos < i) out += stringSlice(str, lastPos, i);
        lastPos = i + 1;
        out += pctByte(c);
        continue;
      }
      if (lastPos < i) out += stringSlice(str, lastPos, i);
      if (c < 0x800) {
        lastPos = i + 1;
        out += pctByte(0xc0 | (c >> 6)) + pctByte(0x80 | (c & 0x3f));
        continue;
      }
      if (c < 0xd800 || c >= 0xe000) {
        lastPos = i + 1;
        out +=
          pctByte(0xe0 | (c >> 12)) +
          pctByte(0x80 | ((c >> 6) & 0x3f)) +
          pctByte(0x80 | (c & 0x3f));
        continue;
      }
      ++i;
      if (i >= len) {
        throw createNodeError('ERR_INVALID_URI', 'URI malformed', P.URIError);
      }
      const c2 = P.stringCharCodeAt(str, i) & 0x3ff;
      lastPos = i + 1;
      c = 0x10000 + (((c & 0x3ff) << 10) | c2);
      out +=
        pctByte(0xf0 | (c >> 18)) +
        pctByte(0x80 | ((c >> 12) & 0x3f)) +
        pctByte(0x80 | ((c >> 6) & 0x3f)) +
        pctByte(0x80 | (c & 0x3f));
    }
    if (lastPos === 0) return str;
    if (lastPos < len) return out + stringSlice(str, lastPos);
    return out;
  }

  function qsUnescape(str) {
    const s = stringReplace(P.String(str), /\+/g, ' ');
    try {
      return intrinsicDecodeURIComponent(s);
    } catch {
      return s;
    }
  }

  function qsParse(str, sep = '&', eq = '=', options) {
    const out = objectCreate(null);
    if (typeof str !== 'string' || str.length === 0) return out;
    const decodeOpt = P.getOpt(options, 'decodeURIComponent');
    const decodeFn = typeof decodeOpt === 'function' ? decodeOpt : qsUnescape;
    const maxKeysOpt = P.getOpt(options, 'maxKeys');
    const maxKeys = typeof maxKeysOpt === 'number' ? maxKeysOpt : 1000;
    const sepStr = sep || '&';
    const eqStr = eq || '=';
    let pos = 0;
    let parsed = 0;
    while (pos <= str.length) {
      if (maxKeys > 0 && parsed >= maxKeys) break;
      const nextSep = stringIndexOf(str, sepStr, pos);
      const end = nextSep === -1 ? str.length : nextSep;
      if (end > pos) {
        const part = stringSlice(str, pos, end);
        const idx = stringIndexOf(part, eqStr);
        const rawK = idx >= 0 ? stringSlice(part, 0, idx) : part;
        const rawV = idx >= 0 ? stringSlice(part, idx + eqStr.length) : '';
        const k = decodeFn(rawK);
        const v = decodeFn(rawV);
        if (out[k] === undefined) {
          out[k] = v;
        } else if (arrayIsArray(out[k])) {
          arrayPush(out[k], v);
        } else {
          out[k] = [out[k], v];
        }
        parsed++;
      }
      if (nextSep === -1) break;
      pos = nextSep + sepStr.length;
    }
    return out;
  }

  function qsStringify(obj, sep = '&', eq = '=', options) {
    if (obj === null || typeof obj !== 'object') return '';
    const encOpt = P.getOpt(options, 'encodeURIComponent');
    const encodeFn = typeof encOpt === 'function' ? encOpt : qsEscape;
    const keys = objectKeys(obj);
    const parts = [];
    for (let i = 0; i < keys.length; i++) {
      const k = keys[i];
      const v = obj[k];
      const ek = encodeFn(k);
      if (arrayIsArray(v)) {
        for (let j = 0; j < v.length; j++) {
          const item = v[j];
          const sv =
            typeof item === 'string' || typeof item === 'number' || typeof item === 'boolean'
              ? encodeFn(P.String(item))
              : '';
          arrayPush(parts, `${ek}${eq}${sv}`);
        }
      } else {
        const sv =
          typeof v === 'string' || typeof v === 'number' || typeof v === 'boolean'
            ? encodeFn(P.String(v))
            : '';
        arrayPush(parts, `${ek}${eq}${sv}`);
      }
    }
    return arrayJoin(parts, sep);
  }

  const querystringModule = {
    parse: qsParse,
    decode: qsParse,
    stringify: qsStringify,
    encode: qsStringify,
    escape: qsEscape,
    unescape: qsUnescape,
  };
  querystringModule.default = querystringModule;

  // ---- node:url ----
  function isAsciiAlpha(cc) {
    return (cc >= 65 && cc <= 90) || (cc >= 97 && cc <= 122);
  }

  function fileURLToPath(url, options) {
    const u = typeof url === 'string' ? new URLCtor(url) : url;
    if (!(u instanceof URLCtor) || u.protocol !== 'file:') {
      throw createNodeError(
        'ERR_INVALID_URL_SCHEME',
        'The URL must be of scheme file',
        TypeErrorCtor,
      );
    }
    const isWin = Boolean(options && typeof options === 'object' && P.getOpt(options, 'windows'));
    const pathname = u.pathname;
    if (isWin) {
      // Reject percent-encoded '/' (%2f/%2F) and '\' (%5c/%5C) per Node.js contract.
      for (let i = 0; i < pathname.length; i++) {
        if (P.stringCharCodeAt(pathname, i) === 37 && i + 2 < pathname.length) {
          const c1 = P.stringCharCodeAt(pathname, i + 1);
          const c2 = P.stringCharCodeAt(pathname, i + 2);
          if ((c1 === 50 && (c2 === 102 || c2 === 70)) || (c1 === 53 && (c2 === 99 || c2 === 67))) {
            const err = createNodeError(
              'ERR_INVALID_FILE_URL_PATH',
              'File URL path must not include encoded \\ or / characters',
              TypeErrorCtor,
            );
            err.input = u;
            throw err;
          }
        }
      }
      const decoded = intrinsicDecodeURIComponent(pathname);
      if (stringIndexOf(decoded, '\0') !== -1) {
        const err = createNodeError(
          'ERR_INVALID_FILE_URL_PATH',
          'File URL path must not contain NUL bytes',
          TypeErrorCtor,
        );
        err.input = u;
        throw err;
      }
      const winPath = stringReplace(decoded, /\//g, '\\');
      if (u.hostname !== '' && u.hostname !== 'localhost') {
        const host = domainToUnicode(u.hostname) || u.hostname;
        return `\\\\${host}${winPath}`;
      }
      if (
        winPath.length < 3 ||
        P.stringCharCodeAt(winPath, 0) !== 92 ||
        !isAsciiAlpha(P.stringCharCodeAt(winPath, 1)) ||
        P.stringCharCodeAt(winPath, 2) !== 58
      ) {
        const err = createNodeError(
          'ERR_INVALID_FILE_URL_PATH',
          'File URL path must be absolute',
          TypeErrorCtor,
        );
        err.input = u;
        throw err;
      }
      return stringSlice(winPath, 1);
    }
    if (u.hostname !== '' && u.hostname !== 'localhost') {
      throw createNodeError(
        'ERR_INVALID_FILE_URL_HOST',
        'File URL host must be "localhost" or empty',
        TypeErrorCtor,
      );
    }
    // Reject percent-encoded '/' (%2f/%2F) before decoding per Node.js contract.
    for (let i = 0; i < pathname.length; i++) {
      if (P.stringCharCodeAt(pathname, i) === 37 && i + 2 < pathname.length) {
        const c1 = P.stringCharCodeAt(pathname, i + 1);
        const c2 = P.stringCharCodeAt(pathname, i + 2);
        if (c1 === 50 && (c2 === 102 || c2 === 70)) {
          const err = createNodeError(
            'ERR_INVALID_FILE_URL_PATH',
            'File URL path must not include encoded / characters',
            TypeErrorCtor,
          );
          err.input = u;
          throw err;
        }
      }
    }
    const decoded = intrinsicDecodeURIComponent(pathname);
    if (stringIndexOf(decoded, '\0') !== -1) {
      const err = createNodeError(
        'ERR_INVALID_FILE_URL_PATH',
        'File URL path must not contain NUL bytes',
        TypeErrorCtor,
      );
      err.input = u;
      throw err;
    }
    return decoded;
  }

  function encodePathChars(str) {
    let out = '';
    for (let i = 0; i < str.length; i++) {
      const c = P.stringCharCodeAt(str, i);
      if (c === 0x25) out += '%25';
      else if (c === 0x5c) out += '%5C';
      else if (c === 0x3f) out += '%3F';
      else if (c === 0x23) out += '%23';
      else if (c === 0x0d) out += '%0D';
      else if (c === 0x0a) out += '%0A';
      else if (c === 0x09) out += '%09';
      else if (c === 0x08) out += '%08';
      else if (c === 0x5b) out += '%5B';
      else if (c === 0x5d) out += '%5D';
      else if (c === 0x5e) out += '%5E';
      else if (c === 0x7c) out += '%7C';
      else if (c === 0x7e) out += '%7E';
      else if (c === 0x20) out += '%20';
      else out += str[i];
    }
    return out;
  }

  function pathToFileURL(filepath, options) {
    if (typeof filepath !== 'string') {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        `The "path" argument must be of type string.${P.formatReceived(filepath)}`,
        TypeErrorCtor,
      );
    }
    const isWin = Boolean(options && typeof options === 'object' && P.getOpt(options, 'windows'));
    if (isWin) {
      let p = filepath;
      if (stringStartsWith(p, '\\\\?\\UNC\\')) {
        p = `\\\\${stringSlice(p, 8)}`;
      } else if (stringStartsWith(p, '\\\\?\\')) {
        p = stringSlice(p, 4);
      }
      if (stringStartsWith(p, '\\\\')) {
        const rest = stringSlice(p, 2);
        const sepIdx = stringIndexOf(rest, '\\');
        if (sepIdx <= 0) {
          throw createNodeError(
            'ERR_INVALID_ARG_VALUE',
            'UNC path must include server and share name',
            TypeErrorCtor,
          );
        }
        const host = stringSlice(rest, 0, sepIdx);
        const tail = stringReplace(stringSlice(rest, sepIdx), /\\/g, '/');
        const u = new URLCtor('file:///');
        u.hostname = host;
        u.pathname = encodePathChars(tail);
        return u;
      }
      const norm = stringReplace(p, /\\/g, '/');
      const withSlash = stringStartsWith(norm, '/') ? norm : `/${norm}`;
      const u = new URLCtor('file:///');
      u.pathname = encodePathChars(withSlash);
      return u;
    }
    let resolved = stringStartsWith(filepath, '/') ? filepath : `/${filepath}`;
    const u = new URLCtor('file:///');
    u.pathname = encodePathChars(resolved);
    return u;
  }

  function punycodeDecodeLabel(input) {
    const base = 36;
    const tMin = 1;
    const tMax = 26;
    const skew = 38;
    const damp = 700;
    const output = [];
    let basic = P.stringLastIndexOf(input, '-');
    if (basic < 0) basic = 0;
    for (let j = 0; j < basic; j++) {
      const cc = P.stringCharCodeAt(input, j);
      if (cc >= 0x80) return null;
      arrayPush(output, cc);
    }
    let n = 128;
    let i = 0;
    let bias = 72;
    for (let idx = basic > 0 ? basic + 1 : 0; idx < input.length; ) {
      const oldi = i;
      let w = 1;
      for (let k = base; ; k += base) {
        if (idx >= input.length) return null;
        const cc = P.stringCharCodeAt(input, idx++);
        let digit;
        if (cc >= 48 && cc <= 57) digit = cc - 22;
        else if (cc >= 65 && cc <= 90) digit = cc - 65;
        else if (cc >= 97 && cc <= 122) digit = cc - 97;
        else return null;
        i += digit * w;
        const t = k <= bias ? tMin : k >= bias + tMax ? tMax : k - bias;
        if (digit < t) break;
        w *= base - t;
      }
      const outLen = output.length + 1;
      let delta = oldi === 0 ? P.mathFloor((i - oldi) / damp) : (i - oldi) >> 1;
      delta += P.mathFloor(delta / outLen);
      let k = 0;
      for (; delta > ((base - tMin) * tMax) >> 1; k += base) {
        delta = P.mathFloor(delta / (base - tMin));
      }
      bias = P.mathFloor(k + ((base - tMin + 1) * delta) / (delta + skew));
      n += P.mathFloor(i / outLen);
      if (n > 0x10ffff) return null;
      i %= outLen;
      P.arraySplice(output, i++, 0, n);
    }
    let str = '';
    for (let j = 0; j < output.length; j++) str += P.stringFromCodePoint(output[j]);
    return str;
  }

  function domainToASCII(domain) {
    try {
      return new URLCtor(`http://${domain}`).hostname;
    } catch {
      return '';
    }
  }

  function domainToUnicode(domain) {
    const ascii = domainToASCII(domain);
    if (!ascii) return '';
    const labels = stringSplit(ascii, '.');
    for (let i = 0; i < labels.length; i++) {
      const lbl = labels[i];
      if (stringStartsWith(lbl, 'xn--')) {
        const dec = punycodeDecodeLabel(stringSlice(lbl, 4));
        if (dec !== null) labels[i] = dec;
      }
    }
    return arrayJoin(labels, '.');
  }

  const { Url, urlParse, urlResolve, urlResolveObject } = createLegacyUrl(
    P,
    qsParse,
    qsStringify,
    domainToASCII,
  );

  function urlFormat(urlObject, options) {
    if (typeof urlObject === 'string') {
      return urlParse(urlObject).format();
    }
    if (urlObject instanceof URLCtor) {
      if (!options) return urlObject.href;
      let href = urlObject.href;
      if (P.getOpt(options, 'fragment') === false) {
        const hashIdx = stringIndexOf(href, '#');
        if (hashIdx !== -1) href = stringSlice(href, 0, hashIdx);
      }
      if (P.getOpt(options, 'search') === false) {
        const qIdx = stringIndexOf(href, '?');
        if (qIdx !== -1) {
          const hashIdx = stringIndexOf(href, '#', qIdx);
          href =
            hashIdx !== -1
              ? stringSlice(href, 0, qIdx) + stringSlice(href, hashIdx)
              : stringSlice(href, 0, qIdx);
        }
      }
      if (P.getOpt(options, 'auth') === false && (urlObject.username || urlObject.password)) {
        const clone = new URLCtor(href);
        clone.username = '';
        clone.password = '';
        href = clone.href;
      }
      return href;
    }
    if (urlObject && typeof urlObject === 'object') {
      return P.reflectApply(Url.prototype.format, urlObject, []);
    }
    throw createNodeError(
      'ERR_INVALID_ARG_TYPE',
      `The "urlObject" argument must be an instance of Object or string.${P.formatReceived(urlObject)}`,
      TypeErrorCtor,
    );
  }

  function urlToHttpOptions(u) {
    if (u === null || typeof u !== 'object') {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        `The "url" argument must be of type object.${P.formatReceived(u)}`,
        TypeErrorCtor,
      );
    }
    let hostname = u.hostname;
    if (
      typeof hostname === 'string' &&
      stringStartsWith(hostname, '[') &&
      P.stringEndsWith(hostname, ']')
    ) {
      hostname = stringSlice(hostname, 1, hostname.length - 1);
    }
    const options = {
      __proto__: null,
      protocol: u.protocol,
      hostname,
      hash: u.hash,
      search: u.search,
      pathname: u.pathname,
      path: `${u.pathname || ''}${u.search || ''}`,
      href: u.href,
    };
    if (u.port !== '') {
      options.port = P.Number(u.port);
    }
    if (u.username || u.password) {
      options.auth = `${intrinsicDecodeURIComponent(u.username)}:${intrinsicDecodeURIComponent(u.password)}`;
    }
    return options;
  }

  const { URL: NodeURL, URLSearchParams: NodeURLSearchParams, URLPattern } = globalsState.whatwgUrl;

  const urlModule = {
    Url,
    URL: NodeURL,
    URLSearchParams: NodeURLSearchParams,
    URLPattern,
    fileURLToPath,
    pathToFileURL,
    domainToASCII,
    domainToUnicode,
    format: urlFormat,
    parse: urlParse,
    resolve: urlResolve,
    resolveObject: urlResolveObject,
    urlToHttpOptions,
  };
  urlModule.default = urlModule;

  return {
    __proto__: null,
    'node:url': urlModule,
    'node:querystring': querystringModule,
  };
}
