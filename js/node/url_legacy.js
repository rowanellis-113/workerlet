// Legacy Node.js URL parser/formatter/resolver ported from Node.js v24.14.0
// MIT lib/url.js (PROTO-ISO-01, zero internalBinding).

export function createLegacyUrl(P, qsParse, qsStringify, domainToASCII) {
  const {
    TypeError: TypeErrorCtor,
    Set: SetCtor,
    Int8Array: Int8ArrayCtor,
    objectAssign,
    objectKeys,
    arrayJoin,
    arrayPush,
    arrayShift,
    arrayPop,
    arrayUnshift,
    arraySplice,
    arrayConcat,
    stringCharCodeAt,
    stringSlice,
    stringSplit,
    stringIndexOf,
    stringToLowerCase,
    stringReplace,
    setHas,
    regexpExec,
    regexpTest,
    decodeURIComponent: decodeURIComp,
    createNodeError,
  } = P;

  const hostlessProtocol = new SetCtor(['javascript', 'javascript:']);
  const slashedProtocol = new SetCtor([
    'http',
    'http:',
    'https',
    'https:',
    'ftp',
    'ftp:',
    'gopher',
    'gopher:',
    'file',
    'file:',
    'ws',
    'ws:',
    'wss',
    'wss:',
  ]);
  const unsafeProtocol = new SetCtor(['javascript', 'javascript:']);

  const protocolPattern = /^[a-z0-9.+-]+:/i;
  const portPattern = /:[0-9]*$/;
  const hostPattern = /^\/\/[^@/]+@[^@/]+/;
  const simplePathPattern = /^(\/\/?(?!\/)[^?\s]*)(\?[^\s]*)?$/;
  const forbiddenHostChars = /[\0\t\n\r #%/:<>?@[\\\]^|]/;
  const forbiddenHostCharsIpv6 = /[\0\t\n\r #%/<>?@\\^|]/;
  const hostnameMaxLen = 255;

  const hexTable = [];
  for (let i = 0; i < 256; i++) {
    arrayPush(hexTable, `%${(i < 16 ? '0' : '') + P.stringToUpperCase(P.numberToString(i, 16))}`);
  }

  const noEscapeAuth = new Int8ArrayCtor([
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 1, 0, 0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 1, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0,
    0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1,
    0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 1, 0,
  ]);

  function encodeAuth(str) {
    let out = '';
    let lastPos = 0;
    const len = str.length;
    for (let i = 0; i < len; i++) {
      let c = stringCharCodeAt(str, i);
      if (c < 0x80) {
        if (noEscapeAuth[c] === 1) continue;
        if (lastPos < i) out += stringSlice(str, lastPos, i);
        lastPos = i + 1;
        out += hexTable[c];
        continue;
      }
      if (lastPos < i) out += stringSlice(str, lastPos, i);
      if (c < 0x800) {
        lastPos = i + 1;
        out += hexTable[0xc0 | (c >> 6)] + hexTable[0x80 | (c & 0x3f)];
        continue;
      }
      if (c < 0xd800 || c >= 0xe000) {
        lastPos = i + 1;
        out +=
          hexTable[0xe0 | (c >> 12)] +
          hexTable[0x80 | ((c >> 6) & 0x3f)] +
          hexTable[0x80 | (c & 0x3f)];
        continue;
      }
      i++;
      const c2 = i < len ? stringCharCodeAt(str, i) & 0x3ff : 0;
      lastPos = i + 1;
      c = 0x10000 + (((c & 0x3ff) << 10) | c2);
      out +=
        hexTable[0xf0 | (c >> 18)] +
        hexTable[0x80 | ((c >> 12) & 0x3f)] +
        hexTable[0x80 | ((c >> 6) & 0x3f)] +
        hexTable[0x80 | (c & 0x3f)];
    }
    if (lastPos === 0) return str;
    if (lastPos < len) return out + stringSlice(str, lastPos);
    return out;
  }

  const escapedCodes = {
    __proto__: null,
    9: '%09',
    10: '%0A',
    13: '%0D',
    32: '%20',
    34: '%22',
    39: '%27',
    60: '%3C',
    62: '%3E',
    92: '%5C',
    94: '%5E',
    96: '%60',
    123: '%7B',
    124: '%7C',
    125: '%7D',
  };

  function autoEscapeStr(rest) {
    let out = '';
    let lastPos = 0;
    for (let i = 0; i < rest.length; i++) {
      const esc = escapedCodes[stringCharCodeAt(rest, i)];
      if (esc) {
        if (i > lastPos) out += stringSlice(rest, lastPos, i);
        out += esc;
        lastPos = i + 1;
      }
    }
    if (lastPos === 0) return rest;
    return lastPos < rest.length ? out + stringSlice(rest, lastPos) : out;
  }

  function isIpv6Hostname(hostname) {
    return (
      hostname.length >= 2 &&
      stringCharCodeAt(hostname, 0) === 91 &&
      stringCharCodeAt(hostname, hostname.length - 1) === 93
    );
  }

  function makeInvalidUrlError(input) {
    const err = createNodeError('ERR_INVALID_URL', 'Invalid URL', TypeErrorCtor);
    err.input = input;
    return err;
  }

  function Url() {
    this.protocol = null;
    this.slashes = null;
    this.auth = null;
    this.host = null;
    this.port = null;
    this.hostname = null;
    this.hash = null;
    this.search = null;
    this.query = null;
    this.pathname = null;
    this.path = null;
    this.href = null;
  }

  Url.prototype.parseHost = function parseHost() {
    let host = this.host;
    const port = regexpExec(portPattern, host);
    if (port) {
      const p = port[0];
      if (p !== ':') this.port = stringSlice(p, 1);
      host = stringSlice(host, 0, host.length - p.length);
    }
    if (host) this.hostname = host;
  };

  Url.prototype.parse = function parse(url, parseQueryString, slashesDenoteHost) {
    if (typeof url !== 'string') {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        `The "url" argument must be of type string.${P.formatReceived(url)}`,
        TypeErrorCtor,
      );
    }
    let hasHash = false;
    let hasAt = false;
    let start = -1;
    let end = -1;
    let rest = '';
    let lastPos = 0;
    for (let i = 0, inWs = false, split = false; i < url.length; ++i) {
      const code = stringCharCodeAt(url, i);
      const isWs = code < 33 || code === 0xa0 || code === 0xfeff;
      if (start === -1) {
        if (isWs) continue;
        lastPos = start = i;
      } else if (inWs) {
        if (!isWs) {
          end = -1;
          inWs = false;
        }
      } else if (isWs) {
        end = i;
        inWs = true;
      }
      if (!split) {
        if (code === 64) {
          hasAt = true;
        } else if (code === 35) {
          hasHash = true;
          split = true;
        } else if (code === 63) {
          split = true;
        } else if (code === 92) {
          if (i - lastPos > 0) rest += stringSlice(url, lastPos, i);
          rest += '/';
          lastPos = i + 1;
        }
      } else if (!hasHash && code === 35) {
        hasHash = true;
      }
    }

    if (start !== -1) {
      if (lastPos === start) {
        rest =
          end === -1 ? (start === 0 ? url : stringSlice(url, start)) : stringSlice(url, start, end);
      } else if (end === -1 && lastPos < url.length) {
        rest += stringSlice(url, lastPos);
      } else if (end !== -1 && lastPos < end) {
        rest += stringSlice(url, lastPos, end);
      }
    }

    if (!slashesDenoteHost && !hasHash && !hasAt) {
      const simplePath = regexpExec(simplePathPattern, rest);
      if (simplePath) {
        this.path = rest;
        this.href = rest;
        this.pathname = simplePath[1];
        if (simplePath[2]) {
          this.search = simplePath[2];
          this.query = parseQueryString
            ? qsParse(stringSlice(this.search, 1))
            : stringSlice(this.search, 1);
        } else if (parseQueryString) {
          this.search = null;
          this.query = { __proto__: null };
        }
        return this;
      }
    }

    let proto = regexpExec(protocolPattern, rest);
    let lowerProto;
    if (proto) {
      proto = proto[0];
      lowerProto = stringToLowerCase(proto);
      this.protocol = lowerProto;
      rest = stringSlice(rest, proto.length);
    }

    let slashes;
    if (slashesDenoteHost || proto || regexpTest(hostPattern, rest)) {
      slashes = stringCharCodeAt(rest, 0) === 47 && stringCharCodeAt(rest, 1) === 47;
      if (slashes && !(proto && setHas(hostlessProtocol, lowerProto))) {
        rest = stringSlice(rest, 2);
        this.slashes = true;
      }
    }

    if (
      !setHas(hostlessProtocol, lowerProto) &&
      (slashes || (proto && !setHas(slashedProtocol, proto)))
    ) {
      let hostEnd = -1;
      let atSign = -1;
      let nonHost = -1;
      for (let i = 0; i < rest.length; ++i) {
        const c = stringCharCodeAt(rest, i);
        if (c === 9 || c === 10 || c === 13) {
          rest = stringSlice(rest, 0, i) + stringSlice(rest, i + 1);
          i -= 1;
          continue;
        }
        if (
          c === 32 ||
          c === 34 ||
          c === 37 ||
          c === 39 ||
          c === 59 ||
          c === 60 ||
          c === 62 ||
          c === 92 ||
          c === 94 ||
          c === 96 ||
          c === 123 ||
          c === 124 ||
          c === 125
        ) {
          if (nonHost === -1) nonHost = i;
        } else if (c === 35 || c === 47 || c === 63) {
          if (nonHost === -1) nonHost = i;
          hostEnd = i;
          break;
        } else if (c === 64) {
          atSign = i;
          nonHost = -1;
        }
      }
      start = 0;
      if (atSign !== -1) {
        this.auth = decodeURIComp(stringSlice(rest, 0, atSign));
        start = atSign + 1;
      }
      if (nonHost === -1) {
        this.host = stringSlice(rest, start);
        rest = '';
      } else {
        this.host = stringSlice(rest, start, nonHost);
        rest = stringSlice(rest, nonHost);
      }

      this.parseHost();
      if (typeof this.hostname !== 'string') this.hostname = '';
      const hostname = this.hostname;
      const ipv6Hostname = isIpv6Hostname(hostname);

      if (!ipv6Hostname) {
        for (let i = 0; i < hostname.length; ++i) {
          const code = stringCharCodeAt(hostname, i);
          if (code === 47 || code === 92 || code === 35 || code === 63 || code === 58) {
            this.hostname = stringSlice(hostname, 0, i);
            rest = `/${stringSlice(hostname, i)}${rest}`;
            break;
          }
        }
      }

      if (this.hostname.length > hostnameMaxLen) {
        this.hostname = '';
      } else {
        this.hostname = stringToLowerCase(this.hostname);
      }

      if (this.hostname !== '') {
        if (ipv6Hostname) {
          if (regexpTest(forbiddenHostCharsIpv6, this.hostname)) {
            throw makeInvalidUrlError(url);
          }
        } else {
          this.hostname = domainToASCII(this.hostname);
          if (this.hostname === '' || regexpTest(forbiddenHostChars, this.hostname)) {
            throw makeInvalidUrlError(url);
          }
        }
      }

      const p = this.port ? `:${this.port}` : '';
      const h = this.hostname || '';
      this.host = h + p;

      if (ipv6Hostname) {
        this.hostname = stringSlice(this.hostname, 1, -1);
        if (rest[0] !== '/') rest = `/${rest}`;
      }
    }

    if (!setHas(unsafeProtocol, lowerProto)) {
      rest = autoEscapeStr(rest);
    }

    let questionIdx = -1;
    let hashIdx = -1;
    for (let i = 0; i < rest.length; ++i) {
      const code = stringCharCodeAt(rest, i);
      if (code === 35) {
        this.hash = stringSlice(rest, i);
        hashIdx = i;
        break;
      } else if (code === 63 && questionIdx === -1) {
        questionIdx = i;
      }
    }

    if (questionIdx !== -1) {
      if (hashIdx === -1) {
        this.search = stringSlice(rest, questionIdx);
        this.query = stringSlice(rest, questionIdx + 1);
      } else {
        this.search = stringSlice(rest, questionIdx, hashIdx);
        this.query = stringSlice(rest, questionIdx + 1, hashIdx);
      }
      if (parseQueryString) this.query = qsParse(this.query);
    } else if (parseQueryString) {
      this.search = null;
      this.query = { __proto__: null };
    }

    const useQuestionIdx = questionIdx !== -1 && (hashIdx === -1 || questionIdx < hashIdx);
    const firstIdx = useQuestionIdx ? questionIdx : hashIdx;
    if (firstIdx === -1) {
      if (rest.length > 0) this.pathname = rest;
    } else if (firstIdx > 0) {
      this.pathname = stringSlice(rest, 0, firstIdx);
    }
    if (setHas(slashedProtocol, lowerProto) && this.hostname && !this.pathname) {
      this.pathname = '/';
    }

    if (this.pathname || this.search) {
      this.path = (this.pathname || '') + (this.search || '');
    }
    this.href = this.format();
    return this;
  };

  Url.prototype.format = function format() {
    let auth = this.auth || '';
    if (auth) {
      auth = `${encodeAuth(auth)}@`;
    }
    let protocol = this.protocol || '';
    if (protocol && stringCharCodeAt(protocol, protocol.length - 1) !== 58) {
      protocol += ':';
    }
    let pathname = this.pathname || '';
    let hash = this.hash || '';
    let host = '';
    let query = '';
    if (this.host) {
      host = auth + this.host;
    } else if (this.hostname) {
      host =
        auth +
        (stringIndexOf(this.hostname, ':') !== -1 && !isIpv6Hostname(this.hostname)
          ? `[${this.hostname}]`
          : this.hostname);
      if (this.port) host += `:${this.port}`;
    }
    if (this.query !== null && typeof this.query === 'object') {
      query = qsStringify(this.query);
    }
    let search = this.search || (query && `?${query}`) || '';

    if (stringIndexOf(pathname, '#') !== -1 || stringIndexOf(pathname, '?') !== -1) {
      pathname = stringReplace(stringReplace(pathname, /#/g, '%23'), /\?/g, '%3F');
    }

    if (this.slashes || setHas(slashedProtocol, protocol)) {
      if (this.slashes || host) {
        if (pathname && stringCharCodeAt(pathname, 0) !== 47) pathname = `/${pathname}`;
        host = `//${host}`;
      } else if (protocol === 'file:' || protocol === 'file') {
        host = '//';
      }
    }

    if (stringIndexOf(search, '#') !== -1) {
      search = stringReplace(search, /#/g, '%23');
    }
    if (hash && stringCharCodeAt(hash, 0) !== 35) hash = `#${hash}`;
    if (search && stringCharCodeAt(search, 0) !== 63) search = `?${search}`;

    return protocol + host + pathname + search + hash;
  };

  Url.prototype.resolve = function resolve(relative) {
    return this.resolveObject(urlParse(relative, false, true)).format();
  };

  Url.prototype.resolveObject = function resolveObject(relative) {
    if (typeof relative === 'string') {
      const rel = new Url();
      rel.parse(relative, false, true);
      relative = rel;
    }
    const result = new Url();
    objectAssign(result, this);
    result.hash = relative.hash;
    if (relative.href === '') {
      result.href = result.format();
      return result;
    }
    if (relative.slashes && !relative.protocol) {
      const rKeys = objectKeys(relative);
      for (let i = 0; i < rKeys.length; i++) {
        const k = rKeys[i];
        if (k !== 'protocol') result[k] = relative[k];
      }
      if (setHas(slashedProtocol, result.protocol) && result.hostname && !result.pathname) {
        result.path = result.pathname = '/';
      }
      result.href = result.format();
      return result;
    }
    if (relative.protocol && relative.protocol !== result.protocol) {
      if (!setHas(slashedProtocol, relative.protocol)) {
        objectAssign(result, relative);
        result.href = result.format();
        return result;
      }
      result.protocol = relative.protocol;
      if (
        !relative.host &&
        !/^file:?$/.test(relative.protocol) &&
        !setHas(hostlessProtocol, relative.protocol)
      ) {
        const relPath = stringSplit(relative.pathname || '', '/');
        while (relPath.length && !(relative.host = arrayShift(relPath)));
        relative.host ||= '';
        relative.hostname ||= '';
        if (relPath[0] !== '') arrayUnshift(relPath, '');
        if (relPath.length < 2) arrayUnshift(relPath, '');
        result.pathname = arrayJoin(relPath, '/');
      } else {
        result.pathname = relative.pathname;
      }
      result.search = relative.search;
      result.query = relative.query;
      result.host = relative.host || '';
      result.auth = relative.auth;
      result.hostname = relative.hostname || relative.host;
      result.port = relative.port;
      if (result.pathname || result.search) {
        result.path = (result.pathname || '') + (result.search || '');
      }
      result.slashes ||= relative.slashes;
      result.href = result.format();
      return result;
    }

    const isSourceAbs = Boolean(result.pathname && stringCharCodeAt(result.pathname, 0) === 47);
    const isRelAbs = Boolean(
      relative.host || (relative.pathname && stringCharCodeAt(relative.pathname, 0) === 47),
    );
    let mustEndAbs = Boolean(isRelAbs || isSourceAbs || (result.host && relative.pathname));
    const removeAllDots = mustEndAbs;
    let srcPath = result.pathname ? stringSplit(result.pathname, '/') : [];
    const relPath = relative.pathname ? stringSplit(relative.pathname, '/') : [];
    const noLeadingSlashes = Boolean(result.protocol && !setHas(slashedProtocol, result.protocol));

    if (noLeadingSlashes) {
      result.hostname = '';
      result.port = null;
      if (result.host) {
        if (srcPath[0] === '') srcPath[0] = result.host;
        else arrayUnshift(srcPath, result.host);
      }
      result.host = '';
      if (relative.protocol) {
        relative.hostname = null;
        relative.port = null;
        result.auth = null;
        if (relative.host) {
          if (relPath[0] === '') relPath[0] = relative.host;
          else arrayUnshift(relPath, relative.host);
        }
        relative.host = null;
      }
      mustEndAbs = mustEndAbs && (relPath[0] === '' || srcPath[0] === '');
    }

    if (isRelAbs) {
      if (relative.host || relative.host === '') {
        if (result.host !== relative.host) result.auth = null;
        result.host = relative.host;
        result.port = relative.port;
      }
      if (relative.hostname || relative.hostname === '') {
        if (result.hostname !== relative.hostname) result.auth = null;
        result.hostname = relative.hostname;
      }
      result.search = relative.search;
      result.query = relative.query;
      srcPath = relPath;
    } else if (relPath.length) {
      arrayPop(srcPath);
      srcPath = arrayConcat(srcPath, relPath);
      result.search = relative.search;
      result.query = relative.query;
    } else if (relative.search !== null && relative.search !== undefined) {
      if (noLeadingSlashes) {
        result.hostname = result.host = arrayShift(srcPath);
        const authInHost =
          result.host && stringIndexOf(result.host, '@') > 0
            ? stringSplit(result.host, '@')
            : false;
        if (authInHost) {
          result.auth = arrayShift(authInHost);
          result.host = result.hostname = arrayShift(authInHost);
        }
      }
      result.search = relative.search;
      result.query = relative.query;
      if (result.pathname !== null || result.search !== null) {
        result.path = (result.pathname || '') + (result.search || '');
      }
      result.href = result.format();
      return result;
    }

    if (!srcPath.length) {
      result.pathname = null;
      result.path = result.search ? `/${result.search}` : null;
      result.href = result.format();
      return result;
    }

    let last = srcPath[srcPath.length - 1];
    const hasTrailingSlash =
      ((result.host || relative.host || srcPath.length > 1) && (last === '.' || last === '..')) ||
      last === '';

    let up = 0;
    for (let i = srcPath.length - 1; i >= 0; i--) {
      last = srcPath[i];
      if (last === '.') {
        arraySplice(srcPath, i, 1);
      } else if (last === '..') {
        arraySplice(srcPath, i, 1);
        up++;
      } else if (up) {
        arraySplice(srcPath, i, 1);
        up--;
      }
    }

    if (!mustEndAbs && !removeAllDots) {
      while (up--) arrayUnshift(srcPath, '..');
    }
    if (
      mustEndAbs &&
      srcPath[0] !== '' &&
      (!srcPath[0] || stringCharCodeAt(srcPath[0], 0) !== 47)
    ) {
      arrayUnshift(srcPath, '');
    }
    const joinedCheck = arrayJoin(srcPath, '/');
    if (
      hasTrailingSlash &&
      (joinedCheck.length === 0 || stringCharCodeAt(joinedCheck, joinedCheck.length - 1) !== 47)
    ) {
      arrayPush(srcPath, '');
    }

    const isAbsolute =
      srcPath[0] === '' || Boolean(srcPath[0] && stringCharCodeAt(srcPath[0], 0) === 47);
    if (noLeadingSlashes) {
      result.hostname = result.host = isAbsolute ? '' : srcPath.length ? arrayShift(srcPath) : '';
      const authInHost =
        result.host && stringIndexOf(result.host, '@') > 0 ? stringSplit(result.host, '@') : false;
      if (authInHost) {
        result.auth = arrayShift(authInHost);
        result.host = result.hostname = arrayShift(authInHost);
      }
    }

    mustEndAbs = mustEndAbs || Boolean(result.host && srcPath.length);
    if (mustEndAbs && !isAbsolute) arrayUnshift(srcPath, '');

    if (!srcPath.length) {
      result.pathname = null;
      result.path = null;
    } else {
      result.pathname = arrayJoin(srcPath, '/');
    }
    if (result.pathname !== null || result.search !== null) {
      result.path = (result.pathname || '') + (result.search || '');
    }
    result.auth = relative.auth || result.auth;
    result.slashes ||= relative.slashes;
    result.href = result.format();
    return result;
  };

  function urlParse(url, parseQueryString, slashesDenoteHost) {
    if (url instanceof Url) return url;
    const obj = new Url();
    obj.parse(url, parseQueryString, slashesDenoteHost);
    return obj;
  }

  function urlResolve(source, relative) {
    return urlParse(source, false, true).resolve(relative);
  }

  function urlResolveObject(source, relative) {
    if (!source) return relative;
    return urlParse(source, false, true).resolveObject(relative);
  }

  return { Url, urlParse, urlResolve, urlResolveObject };
}
