// workerlet node:path implementation (PATH-ISO-01 & PROTO-ISO-01).
//
// Security/determinism invariant PATH-ISO-01:
// - Across Linux, macOS, and Windows, node:path default and named exports
//   ALWAYS bind to POSIX semantics with virtual cwd "/".
// - Pure-algorithmic path.posix and path.win32 are both exported.

export function initNodePathModules(P, _native, _globalsState) {
  const {
    TypeError: TypeErrorCtor,
    stringCharCodeAt,
    stringSlice,
    stringSplit,
    stringIndexOf,
    stringLastIndexOf,
    stringStartsWith,
    stringEndsWith,
    stringToLowerCase,
    arrayPush,
    arrayJoin,
    createNodeError,
  } = P;

  function assertPath(p) {
    if (typeof p !== 'string') {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        `The "path" argument must be of type string. Received ${typeof p}`,
        TypeErrorCtor,
      );
    }
  }

  function isPosixSep(c) {
    return c === 47; // '/'
  }

  function isWinSep(c) {
    return c === 47 || c === 92; // '/' or '\\'
  }

  function isWindowsDeviceRoot(c) {
    return (c >= 65 && c <= 90) || (c >= 97 && c <= 122);
  }

  function normalizeString(path, allowAboveRoot, sep, isSep) {
    let res = '';
    let lastSegmentLength = 0;
    let lastSlash = -1;
    let dots = 0;
    let code = 0;
    for (let i = 0; i <= path.length; ++i) {
      if (i < path.length) code = stringCharCodeAt(path, i);
      else if (isSep(code)) break;
      else code = 47;

      if (isSep(code)) {
        if (lastSlash === i - 1 || dots === 1) {
          // noop
        } else if (dots === 2) {
          if (
            res.length < 2 ||
            lastSegmentLength !== 2 ||
            stringCharCodeAt(res, res.length - 1) !== 46 ||
            stringCharCodeAt(res, res.length - 2) !== 46
          ) {
            if (res.length > 2) {
              const lastSlashIdx = stringLastIndexOf(res, sep);
              if (lastSlashIdx === -1) {
                res = '';
                lastSegmentLength = 0;
              } else {
                res = stringSlice(res, 0, lastSlashIdx);
                lastSegmentLength = res.length - 1 - stringLastIndexOf(res, sep);
              }
              lastSlash = i;
              dots = 0;
              continue;
            } else if (res.length !== 0) {
              res = '';
              lastSegmentLength = 0;
              lastSlash = i;
              dots = 0;
              continue;
            }
          }
          if (allowAboveRoot) {
            res += res.length > 0 ? `${sep}..` : '..';
            lastSegmentLength = 2;
          }
        } else {
          if (res.length > 0) res += `${sep}${stringSlice(path, lastSlash + 1, i)}`;
          else res = stringSlice(path, lastSlash + 1, i);
          lastSegmentLength = i - lastSlash - 1;
        }
        lastSlash = i;
        dots = 0;
      } else if (code === 46 && dots !== -1) {
        ++dots;
      } else {
        dots = -1;
      }
    }
    return res;
  }

  function formatPath(sep, pathObject) {
    if (pathObject === null || typeof pathObject !== 'object') {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        `The "pathObject" argument must be of type object.${P.formatReceived(pathObject)}`,
        TypeErrorCtor,
      );
    }
    const dir = pathObject.dir || pathObject.root;
    let ext = pathObject.ext || '';
    if (ext && stringCharCodeAt(ext, 0) !== 46) ext = `.${ext}`;
    const base = pathObject.base || `${pathObject.name || ''}${ext}`;
    if (!dir) return base;
    return dir === pathObject.root ? `${dir}${base}` : `${dir}${sep}${base}`;
  }

  function matchGlobImpl(pathStr, pattern, isWin) {
    if (typeof pathStr !== 'string') {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        `The "path" argument must be of type string.${P.formatReceived(pathStr)}`,
        TypeErrorCtor,
      );
    }
    if (typeof pattern !== 'string') {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        `The "pattern" argument must be of type string.${P.formatReceived(pattern)}`,
        TypeErrorCtor,
      );
    }
    const pNorm = isWin ? P.stringReplace(pathStr, /\\/g, '/') : pathStr;
    let gNorm = isWin ? P.stringReplace(pattern, /\\/g, '/') : pattern;
    // Collapse consecutive **/** segments to prevent exponential regex backtracking (PR32-P1-12).
    gNorm = P.stringReplace(gNorm, /(\*\*\/)+/g, '**/');
    function translateGlobFragment(frag) {
      let out = '';
      let idx = 0;
      while (idx < frag.length) {
        const ch = frag[idx];
        if (ch === '*') {
          if (frag[idx + 1] === '*') {
            if (frag[idx + 2] === '/') {
              out += '(?:.*/)?';
              idx += 3;
            } else {
              out += '.*';
              idx += 2;
            }
          } else {
            out += '[^/]*';
            idx++;
          }
        } else if (ch === '?') {
          out += '[^/]';
          idx++;
        } else if (ch === '[') {
          let j = idx + 1;
          let cls = '[';
          if (j < frag.length && (frag[j] === '!' || frag[j] === '^')) {
            cls += '^';
            j++;
          }
          while (j < frag.length && frag[j] !== ']') {
            if (frag[j] === '\\' && j + 1 < frag.length) {
              cls += `\\${frag[j + 1]}`;
              j += 2;
            } else {
              cls += frag[j];
              j++;
            }
          }
          if (j < frag.length && frag[j] === ']') {
            out += `${cls}]`;
            idx = j + 1;
          } else {
            out += '\\[';
            idx++;
          }
        } else if (ch === '{') {
          let depth = 1;
          let j = idx + 1;
          const alts = [];
          let start = j;
          while (j < frag.length && depth > 0) {
            if (frag[j] === '{') depth++;
            else if (frag[j] === '}') {
              depth--;
              if (depth === 0) {
                arrayPush(alts, stringSlice(frag, start, j));
                break;
              }
            } else if (frag[j] === ',' && depth === 1) {
              arrayPush(alts, stringSlice(frag, start, j));
              start = j + 1;
            }
            j++;
          }
          if (depth === 0 && alts.length > 0) {
            const translated = [];
            for (let k = 0; k < alts.length; k++) {
              arrayPush(translated, translateGlobFragment(alts[k]));
            }
            out += `(?:${arrayJoin(translated, '|')})`;
            idx = j + 1;
          } else {
            out += '\\{';
            idx++;
          }
        } else if (P.stringIncludes('.+^$()|\\', ch)) {
          out += `\\${ch}`;
          idx++;
        } else {
          out += ch;
          idx++;
        }
      }
      return out;
    }
    const re = `^${translateGlobFragment(gNorm)}$`;
    return P.regexpTest(new P.RegExp(re), pNorm);
  }

  // ---- POSIX implementation ----
  const posix = {
    sep: '/',
    delimiter: ':',
    resolve(...args) {
      let resolvedPath = '';
      let resolvedAbsolute = false;
      for (let i = args.length - 1; i >= -1 && !resolvedAbsolute; i--) {
        const path = i >= 0 ? args[i] : '/';
        assertPath(path);
        if (path.length === 0) continue;
        resolvedPath = `${path}/${resolvedPath}`;
        resolvedAbsolute = stringCharCodeAt(path, 0) === 47;
      }
      resolvedPath = normalizeString(resolvedPath, !resolvedAbsolute, '/', isPosixSep);
      if (resolvedAbsolute) {
        return `/${resolvedPath}`;
      }
      return resolvedPath.length > 0 ? resolvedPath : '.';
    },
    normalize(path) {
      assertPath(path);
      if (path.length === 0) return '.';
      const isAbsolute = stringCharCodeAt(path, 0) === 47;
      const trailingSep = stringCharCodeAt(path, path.length - 1) === 47;
      let norm = normalizeString(path, !isAbsolute, '/', isPosixSep);
      if (norm.length === 0) {
        if (isAbsolute) return '/';
        return trailingSep ? './' : '.';
      }
      if (trailingSep) norm += '/';
      return isAbsolute ? `/${norm}` : norm;
    },
    isAbsolute(path) {
      assertPath(path);
      return path.length > 0 && stringCharCodeAt(path, 0) === 47;
    },
    join(...args) {
      if (args.length === 0) return '.';
      let joined;
      for (let i = 0; i < args.length; ++i) {
        const arg = args[i];
        assertPath(arg);
        if (arg.length > 0) {
          joined = joined === undefined ? arg : `${joined}/${arg}`;
        }
      }
      if (joined === undefined) return '.';
      return posix.normalize(joined);
    },
    relative(from, to) {
      assertPath(from);
      assertPath(to);
      if (from === to) return '';
      from = posix.resolve(from);
      to = posix.resolve(to);
      if (from === to) return '';
      const fromStart = 1;
      const fromEnd = from.length;
      const fromLen = fromEnd - fromStart;
      const toStart = 1;
      const toLen = to.length - toStart;
      const length = fromLen < toLen ? fromLen : toLen;
      let lastCommonSep = -1;
      let i = 0;
      for (; i < length; i++) {
        const fromCode = stringCharCodeAt(from, fromStart + i);
        if (fromCode !== stringCharCodeAt(to, toStart + i)) break;
        if (fromCode === 47) lastCommonSep = i;
      }
      if (i === length) {
        if (toLen > length) {
          if (stringCharCodeAt(to, toStart + i) === 47) return stringSlice(to, toStart + i + 1);
          if (i === 0) return stringSlice(to, toStart + i);
        } else if (fromLen > length) {
          if (stringCharCodeAt(from, fromStart + i) === 47) lastCommonSep = i;
          else if (i === 0) lastCommonSep = 0;
        }
      }
      let out = '';
      for (i = fromStart + lastCommonSep + 1; i <= fromEnd; ++i) {
        if (i === fromEnd || stringCharCodeAt(from, i) === 47) {
          out += out.length === 0 ? '..' : '/..';
        }
      }
      return `${out}${stringSlice(to, toStart + lastCommonSep)}`;
    },
    toNamespacedPath(path) {
      return path;
    },
    dirname(path) {
      assertPath(path);
      if (path.length === 0) return '.';
      const hasRoot = stringCharCodeAt(path, 0) === 47;
      let end = -1;
      let matchedSlash = true;
      for (let i = path.length - 1; i >= 1; --i) {
        if (stringCharCodeAt(path, i) === 47) {
          if (!matchedSlash) {
            end = i;
            break;
          }
        } else {
          matchedSlash = false;
        }
      }
      if (end === -1) return hasRoot ? '/' : '.';
      if (hasRoot && end === 1) return '//';
      return stringSlice(path, 0, end);
    },
    basename(path, suffix) {
      if (suffix !== undefined && typeof suffix !== 'string') {
        throw createNodeError(
          'ERR_INVALID_ARG_TYPE',
          'The "suffix" argument must be of type string.',
          TypeErrorCtor,
        );
      }
      assertPath(path);
      let start = 0;
      let end = -1;
      let matchedSlash = true;
      for (let i = path.length - 1; i >= 0; --i) {
        if (stringCharCodeAt(path, i) === 47) {
          if (!matchedSlash) {
            start = i + 1;
            break;
          }
        } else if (end === -1) {
          matchedSlash = false;
          end = i + 1;
        }
      }
      if (end === -1) return '';
      const base = stringSlice(path, start, end);
      if (
        suffix &&
        suffix.length > 0 &&
        (suffix.length < base.length || (suffix.length === base.length && start === 0)) &&
        stringEndsWith(base, suffix)
      ) {
        return stringSlice(base, 0, base.length - suffix.length);
      }
      return base;
    },
    extname(path) {
      assertPath(path);
      let startDot = -1;
      let startPart = 0;
      let end = -1;
      let matchedSlash = true;
      let preDotState = 0;
      for (let i = path.length - 1; i >= 0; --i) {
        const code = stringCharCodeAt(path, i);
        if (code === 47) {
          if (!matchedSlash) {
            startPart = i + 1;
            break;
          }
          continue;
        }
        if (end === -1) {
          matchedSlash = false;
          end = i + 1;
        }
        if (code === 46) {
          if (startDot === -1) startDot = i;
          else if (preDotState !== 1) preDotState = 1;
        } else if (startDot !== -1) {
          preDotState = -1;
        }
      }
      if (
        startDot === -1 ||
        end === -1 ||
        preDotState === 0 ||
        (preDotState === 1 && startDot === end - 1 && startDot === startPart + 1)
      ) {
        return '';
      }
      return stringSlice(path, startDot, end);
    },
    format(pathObject) {
      return formatPath('/', pathObject);
    },
    matchesGlob(path, pattern) {
      return matchGlobImpl(path, pattern, false);
    },
    parse(path) {
      assertPath(path);
      const ret = { root: '', dir: '', base: '', ext: '', name: '' };
      if (path.length === 0) return ret;
      const isAbsolute = stringCharCodeAt(path, 0) === 47;
      let start;
      if (isAbsolute) {
        ret.root = '/';
        start = 1;
      } else {
        start = 0;
      }
      let startDot = -1;
      let startPart = 0;
      let end = -1;
      let matchedSlash = true;
      let i = path.length - 1;
      let preDotState = 0;
      for (; i >= start; --i) {
        const code = stringCharCodeAt(path, i);
        if (code === 47) {
          if (!matchedSlash) {
            startPart = i + 1;
            break;
          }
          continue;
        }
        if (end === -1) {
          matchedSlash = false;
          end = i + 1;
        }
        if (code === 46) {
          if (startDot === -1) startDot = i;
          else if (preDotState !== 1) preDotState = 1;
        } else if (startDot !== -1) {
          preDotState = -1;
        }
      }
      if (end !== -1) {
        const s = startPart === 0 && isAbsolute ? 1 : startPart;
        if (
          startDot === -1 ||
          preDotState === 0 ||
          (preDotState === 1 && startDot === end - 1 && startDot === startPart + 1)
        ) {
          ret.base = ret.name = stringSlice(path, s, end);
        } else {
          ret.name = stringSlice(path, s, startDot);
          ret.base = stringSlice(path, s, end);
          ret.ext = stringSlice(path, startDot, end);
        }
      }
      if (startPart > 0) ret.dir = stringSlice(path, 0, startPart - 1);
      else if (isAbsolute) ret.dir = '/';
      return ret;
    },
  };

  // ---- Pure-algorithmic Win32 implementation ----
  const win32 = {
    sep: '\\',
    delimiter: ';',
    isAbsolute(path) {
      assertPath(path);
      const len = path.length;
      if (len === 0) return false;
      const code = stringCharCodeAt(path, 0);
      return (
        isWinSep(code) ||
        (len > 2 &&
          isWindowsDeviceRoot(code) &&
          stringCharCodeAt(path, 1) === 58 &&
          isWinSep(stringCharCodeAt(path, 2)))
      );
    },
    normalize(path) {
      assertPath(path);
      const len = path.length;
      if (len === 0) return '.';
      let rootEnd = 0;
      let device;
      let isAbsolute = false;
      const code = stringCharCodeAt(path, 0);
      if (len === 1) return isWinSep(code) ? '\\' : path;
      // CVE-2025-27210: Windows reserved device name guard matching Node.js v24.14.0.
      const isWinReservedDevicePrefix = (seg) => {
        // Strip trailing dots/spaces before checking reserved base name (e.g., CON.:..\bar).
        let end = seg.length;
        while (end > 0 && (seg[end - 1] === '.' || seg[end - 1] === ' ')) end--;
        const up = P.stringToUpperCase(stringSlice(seg, 0, end));
        if (
          up === 'CON' ||
          up === 'PRN' ||
          up === 'AUX' ||
          up === 'NUL' ||
          up === 'CONIN$' ||
          up === 'CONOUT$'
        ) {
          return true;
        }
        if (up.length === 4 && (stringStartsWith(up, 'COM') || stringStartsWith(up, 'LPT'))) {
          const c = stringCharCodeAt(up, 3);
          return (c >= 49 && c <= 57) || c === 0x00b9 || c === 0x00b2 || c === 0x00b3;
        }
        return false;
      };
      if (isWinSep(code)) {
        isAbsolute = true;
        if (isWinSep(stringCharCodeAt(path, 1))) {
          let j = 2;
          let last = j;
          while (j < len && !isWinSep(stringCharCodeAt(path, j))) j++;
          if (j < len && j !== last) {
            const firstPart = stringSlice(path, last, j);
            if (firstPart === '.' || firstPart === '?') {
              // PR32-R2-P1-6: Handle \\?\COM1:.\..\..\foo2.js (vector #71): pin
              // extended-device namespace + reserved device root so '..' cannot escape.
              let nextStart = j;
              while (nextStart < len && isWinSep(stringCharCodeAt(path, nextStart))) nextStart++;
              let nextEnd = nextStart;
              while (nextEnd < len && !isWinSep(stringCharCodeAt(path, nextEnd))) nextEnd++;
              const nextSeg = stringSlice(path, nextStart, nextEnd);
              const devColon = stringIndexOf(nextSeg, ':');
              if (devColon > 1 && isWinReservedDevicePrefix(stringSlice(nextSeg, 0, devColon))) {
                device = `\\\\${firstPart}\\${stringSlice(nextSeg, 0, devColon + 1)}`;
                rootEnd = nextStart + devColon + 1;
              } else {
                device = `\\\\${firstPart}`;
                rootEnd = j;
              }
            } else {
              last = j;
              while (j < len && isWinSep(stringCharCodeAt(path, j))) j++;
              if (j < len && j !== last) {
                last = j;
                while (j < len && !isWinSep(stringCharCodeAt(path, j))) j++;
                if (j === len) {
                  return `\\\\${firstPart}\\${stringSlice(path, last)}\\`;
                }
                if (j !== last) {
                  device = `\\\\${firstPart}\\${stringSlice(path, last, j)}`;
                  rootEnd = j;
                }
              }
            }
          }
        } else {
          rootEnd = 1;
        }
      } else if (isWindowsDeviceRoot(code) && stringCharCodeAt(path, 1) === 58) {
        device = stringSlice(path, 0, 2);
        rootEnd = 2;
        if (len > 2 && isWinSep(stringCharCodeAt(path, 2))) {
          isAbsolute = true;
          rootEnd = 3;
        }
      }
      // Handle relative paths starting with a Windows reserved device + ':' or '.'
      // (e.g., CON:../foo, COM¹:.\..\..\foo, COM9., CON:, COM10:, etc.)
      if (!isAbsolute && device === undefined) {
        const colonIdx = stringIndexOf(path, ':');
        if (colonIdx > 1) {
          const prefix = stringSlice(path, 0, colonIdx);
          const hasSepBeforeColon =
            stringIndexOf(prefix, '\\') !== -1 || stringIndexOf(prefix, '/') !== -1;
          if (!hasSepBeforeColon) {
            const afterColon = stringSlice(path, colonIdx + 1);
            if (isWinReservedDevicePrefix(prefix)) {
              if (afterColon.length === 0) {
                return `.\\${prefix}:.`;
              }
              if (afterColon[0] === ':') {
                return `.\\${prefix}:${P.stringReplace(afterColon, /\//g, '\\')}`;
              }
              const trailingSep = isWinSep(stringCharCodeAt(afterColon, afterColon.length - 1));
              let rest = afterColon;
              while (rest.length > 0 && isWinSep(stringCharCodeAt(rest, 0))) {
                rest = stringSlice(rest, 1);
              }
              let normRest = normalizeString(rest, true, '\\', isWinSep);
              if (normRest.length === 0) normRest = '.';
              if (trailingSep && normRest[normRest.length - 1] !== '\\') normRest += '\\';
              return `.\\${prefix}:${normRest}`;
            }
          }
        }
      }
      let tail =
        rootEnd < len
          ? normalizeString(stringSlice(path, rootEnd), !isAbsolute, '\\', isWinSep)
          : '';
      if (tail.length === 0 && !isAbsolute) tail = '.';
      if (tail.length > 0 && isWinSep(stringCharCodeAt(path, len - 1))) tail += '\\';
      if (!isAbsolute && device === undefined) {
        const firstSep = (() => {
          const idx = stringIndexOf(tail, '\\');
          return idx === -1 ? tail.length : idx;
        })();
        const firstSeg = stringSlice(tail, 0, firstSep);
        const firstColon = stringIndexOf(firstSeg, ':');
        const endsWithDot = firstSeg.length > 1 && firstSeg[firstSeg.length - 1] === '.';
        if (
          (tail.length >= 2 &&
            isWindowsDeviceRoot(stringCharCodeAt(tail, 0)) &&
            stringCharCodeAt(tail, 1) === 58) ||
          tail === '??' ||
          stringStartsWith(tail, '??\\') ||
          (firstColon > 1 &&
            (firstColon === firstSeg.length - 1 ||
              isWinReservedDevicePrefix(stringSlice(firstSeg, 0, firstColon)))) ||
          (endsWithDot && isWinReservedDevicePrefix(stringSlice(firstSeg, 0, -1)))
        ) {
          tail = `.\\${tail}`;
        }
      }
      if (device === undefined) {
        return isAbsolute ? `\\${tail}` : tail;
      }
      return isAbsolute ? `${device}\\${tail}` : `${device}${tail}`;
    },
    join(...args) {
      if (args.length === 0) return '.';
      let joined;
      let firstPart;
      for (let i = 0; i < args.length; ++i) {
        const arg = args[i];
        assertPath(arg);
        if (arg.length > 0) {
          if (joined === undefined) joined = firstPart = arg;
          else joined += `\\${arg}`;
        }
      }
      if (joined === undefined) return '.';
      // Match Node.js lib/path.js win32.join: avoid turning a single leading
      // slash in the first non-empty arg into a UNC path when joined with '\\'.
      let needsReplace = true;
      let slashCount = 0;
      if (isWinSep(stringCharCodeAt(firstPart, 0))) {
        ++slashCount;
        const firstLen = firstPart.length;
        if (firstLen > 1 && isWinSep(stringCharCodeAt(firstPart, 1))) {
          ++slashCount;
          if (firstLen > 2) {
            if (isWinSep(stringCharCodeAt(firstPart, 2))) ++slashCount;
            else needsReplace = false;
          }
        }
      }
      if (needsReplace) {
        while (slashCount < joined.length && isWinSep(stringCharCodeAt(joined, slashCount))) {
          ++slashCount;
        }
        if (slashCount >= 2) {
          joined = `\\${stringSlice(joined, slashCount)}`;
        }
      }
      // CVE-2025-27210: Guard Windows reserved device names (including superscript
      // COM¹..³ / LPT¹..³ and CONIN$/CONOUT$) in win32.join before delegating.
      let segStart = 0;
      let hasReservedDevice = false;
      for (let i = 0; i <= joined.length; i++) {
        if (i === joined.length || joined[i] === '\\' || joined[i] === '/') {
          if (i > segStart) {
            const seg = stringSlice(joined, segStart, i);
            const colonIdx = stringIndexOf(seg, ':');
            if (colonIdx >= 3 && colonIdx <= 6) {
              const up = P.stringToUpperCase(stringSlice(seg, 0, colonIdx));
              const c3 = up.length === 4 ? stringCharCodeAt(up, 3) : 0;
              if (
                up === 'CON' ||
                up === 'PRN' ||
                up === 'AUX' ||
                up === 'NUL' ||
                up === 'CONIN$' ||
                up === 'CONOUT$' ||
                (colonIdx === 4 &&
                  (stringStartsWith(up, 'COM') || stringStartsWith(up, 'LPT')) &&
                  ((c3 >= 49 && c3 <= 57) || c3 === 0x00b9 || c3 === 0x00b2 || c3 === 0x00b3))
              ) {
                hasReservedDevice = true;
                break;
              }
            }
          }
          segStart = i + 1;
        }
      }
      if (hasReservedDevice) {
        return P.stringReplace(joined, /\//g, '\\');
      }
      return win32.normalize(joined);
    },
    resolve(...args) {
      let resolvedDevice = '';
      let resolvedTail = '';
      let resolvedAbsolute = false;
      for (let i = args.length - 1; i >= -1; i--) {
        const path = i >= 0 ? args[i] : 'C:\\';
        assertPath(path);
        if (path.length === 0) continue;
        const len = path.length;
        let rootEnd = 0;
        let device = '';
        let isAbsolute = false;
        const code = stringCharCodeAt(path, 0);
        if (len === 1) {
          if (isWinSep(code)) {
            rootEnd = 1;
            isAbsolute = true;
          }
        } else if (isWinSep(code)) {
          isAbsolute = true;
          if (isWinSep(stringCharCodeAt(path, 1))) {
            let j = 2;
            let last = j;
            while (j < len && !isWinSep(stringCharCodeAt(path, j))) j++;
            if (j < len && j !== last) {
              const firstPart = stringSlice(path, last, j);
              last = j;
              while (j < len && isWinSep(stringCharCodeAt(path, j))) j++;
              if (j < len && j !== last) {
                last = j;
                while (j < len && !isWinSep(stringCharCodeAt(path, j))) j++;
                if (j === len) {
                  device = `\\\\${firstPart}\\${stringSlice(path, last)}`;
                  rootEnd = j;
                } else if (j !== last) {
                  device = `\\\\${firstPart}\\${stringSlice(path, last, j)}`;
                  rootEnd = j;
                }
              }
            }
          } else {
            rootEnd = 1;
          }
        } else if (isWindowsDeviceRoot(code) && stringCharCodeAt(path, 1) === 58) {
          device = stringSlice(path, 0, 2);
          rootEnd = 2;
          if (len > 2 && isWinSep(stringCharCodeAt(path, 2))) {
            isAbsolute = true;
            rootEnd = 3;
          }
        }
        if (device.length > 0) {
          if (resolvedDevice.length > 0) {
            if (stringToLowerCase(device) !== stringToLowerCase(resolvedDevice)) continue;
          } else {
            resolvedDevice = device;
          }
        }
        if (resolvedAbsolute) {
          if (resolvedDevice.length > 0) break;
        } else {
          resolvedTail = `${stringSlice(path, rootEnd)}\\${resolvedTail}`;
          resolvedAbsolute = isAbsolute;
          if (isAbsolute && resolvedDevice.length > 0) break;
        }
      }
      resolvedTail = normalizeString(resolvedTail, !resolvedAbsolute, '\\', isWinSep);
      return resolvedAbsolute
        ? `${resolvedDevice}\\${resolvedTail}`
        : `${resolvedDevice}${resolvedTail}` || '.';
    },
    relative(from, to) {
      assertPath(from);
      assertPath(to);
      if (from === to) return '';
      const fromOrig = win32.resolve(from);
      const toOrig = win32.resolve(to);
      if (fromOrig === toOrig) return '';
      const fromLow = stringToLowerCase(fromOrig);
      const toLow = stringToLowerCase(toOrig);
      if (fromLow === toLow) return '';
      const fromParts = stringSplit(fromOrig, '\\');
      const toParts = stringSplit(toOrig, '\\');
      if (stringToLowerCase(fromParts[0]) !== stringToLowerCase(toParts[0])) return toOrig;
      let i = 0;
      const minLen = fromParts.length < toParts.length ? fromParts.length : toParts.length;
      while (i < minLen && stringToLowerCase(fromParts[i]) === stringToLowerCase(toParts[i])) i++;
      const up = [];
      for (let j = i; j < fromParts.length; j++) {
        if (fromParts[j].length > 0) P.arrayPush(up, '..');
      }
      for (let j = i; j < toParts.length; j++) {
        if (toParts[j].length > 0) P.arrayPush(up, toParts[j]);
      }
      return arrayJoin(up, '\\');
    },
    toNamespacedPath(path) {
      return path;
    },
    dirname(path) {
      assertPath(path);
      const len = path.length;
      if (len === 0) return '.';
      let rootEnd = -1;
      let offset = 0;
      const code = stringCharCodeAt(path, 0);
      if (len === 1) return isWinSep(code) ? path : '.';
      if (isWinSep(code)) {
        rootEnd = offset = 1;
        if (isWinSep(stringCharCodeAt(path, 1))) {
          let j = 2;
          let last = j;
          while (j < len && !isWinSep(stringCharCodeAt(path, j))) j++;
          if (j < len && j !== last) {
            last = j;
            while (j < len && isWinSep(stringCharCodeAt(path, j))) j++;
            if (j < len && j !== last) {
              last = j;
              while (j < len && !isWinSep(stringCharCodeAt(path, j))) j++;
              if (j === len) return path;
              if (j !== last) {
                rootEnd = offset = j + 1;
              }
            }
          }
        }
      } else if (isWindowsDeviceRoot(code) && stringCharCodeAt(path, 1) === 58) {
        rootEnd = len > 2 && isWinSep(stringCharCodeAt(path, 2)) ? 3 : 2;
        offset = rootEnd;
      }
      let end = -1;
      let matchedSlash = true;
      for (let i = len - 1; i >= offset; --i) {
        if (isWinSep(stringCharCodeAt(path, i))) {
          if (!matchedSlash) {
            end = i;
            break;
          }
        } else {
          matchedSlash = false;
        }
      }
      if (end === -1) {
        if (rootEnd === -1) return '.';
        end = rootEnd;
      }
      return stringSlice(path, 0, end);
    },
    basename(path, suffix) {
      if (suffix !== undefined && typeof suffix !== 'string') {
        throw createNodeError(
          'ERR_INVALID_ARG_TYPE',
          'The "suffix" argument must be of type string.',
          TypeErrorCtor,
        );
      }
      assertPath(path);
      let start = 0;
      let end = -1;
      let matchedSlash = true;
      if (
        path.length >= 2 &&
        isWindowsDeviceRoot(stringCharCodeAt(path, 0)) &&
        stringCharCodeAt(path, 1) === 58
      ) {
        start = 2;
      }
      for (let i = path.length - 1; i >= start; --i) {
        if (isWinSep(stringCharCodeAt(path, i))) {
          if (!matchedSlash) {
            start = i + 1;
            break;
          }
        } else if (end === -1) {
          matchedSlash = false;
          end = i + 1;
        }
      }
      if (end === -1) return '';
      const base = stringSlice(path, start, end);
      if (
        suffix &&
        suffix.length > 0 &&
        (suffix.length < base.length || (suffix.length === base.length && start === 0)) &&
        stringEndsWith(base, suffix)
      ) {
        return stringSlice(base, 0, base.length - suffix.length);
      }
      return base;
    },
    extname(path) {
      assertPath(path);
      let start = 0;
      let startDot = -1;
      let startPart = 0;
      let end = -1;
      let matchedSlash = true;
      let preDotState = 0;
      if (
        path.length >= 2 &&
        stringCharCodeAt(path, 1) === 58 &&
        isWindowsDeviceRoot(stringCharCodeAt(path, 0))
      ) {
        start = startPart = 2;
      }
      for (let i = path.length - 1; i >= start; --i) {
        const code = stringCharCodeAt(path, i);
        if (isWinSep(code)) {
          if (!matchedSlash) {
            startPart = i + 1;
            break;
          }
          continue;
        }
        if (end === -1) {
          matchedSlash = false;
          end = i + 1;
        }
        if (code === 46) {
          if (startDot === -1) startDot = i;
          else if (preDotState !== 1) preDotState = 1;
        } else if (startDot !== -1) {
          preDotState = -1;
        }
      }
      if (
        startDot === -1 ||
        end === -1 ||
        preDotState === 0 ||
        (preDotState === 1 && startDot === end - 1 && startDot === startPart + 1)
      ) {
        return '';
      }
      return stringSlice(path, startDot, end);
    },
    format(pathObject) {
      return formatPath('\\', pathObject);
    },
    matchesGlob(path, pattern) {
      return matchGlobImpl(path, pattern, true);
    },
    parse(path) {
      assertPath(path);
      const ret = { root: '', dir: '', base: '', ext: '', name: '' };
      if (path.length === 0) return ret;
      const len = path.length;
      let rootEnd = 0;
      let code = stringCharCodeAt(path, 0);
      if (len === 1) {
        if (isWinSep(code)) {
          ret.root = ret.dir = path;
          return ret;
        }
        ret.base = ret.name = path;
        return ret;
      }
      if (isWinSep(code)) {
        rootEnd = 1;
        if (isWinSep(stringCharCodeAt(path, 1))) {
          let j = 2;
          let last = j;
          while (j < len && !isWinSep(stringCharCodeAt(path, j))) j++;
          if (j < len && j !== last) {
            last = j;
            while (j < len && isWinSep(stringCharCodeAt(path, j))) j++;
            if (j < len && j !== last) {
              last = j;
              while (j < len && !isWinSep(stringCharCodeAt(path, j))) j++;
              if (j === len) {
                rootEnd = j;
              } else if (j !== last) {
                rootEnd = j + 1;
              }
            }
          }
        }
      } else if (isWindowsDeviceRoot(code) && stringCharCodeAt(path, 1) === 58) {
        if (len <= 2) {
          ret.root = ret.dir = path;
          return ret;
        }
        rootEnd = 2;
        if (isWinSep(stringCharCodeAt(path, 2))) {
          if (len === 3) {
            ret.root = ret.dir = path;
            return ret;
          }
          rootEnd = 3;
        }
      }
      if (rootEnd > 0) ret.root = stringSlice(path, 0, rootEnd);
      let startDot = -1;
      let startPart = rootEnd;
      let end = -1;
      let matchedSlash = true;
      let i = len - 1;
      let preDotState = 0;
      for (; i >= rootEnd; --i) {
        code = stringCharCodeAt(path, i);
        if (isWinSep(code)) {
          if (!matchedSlash) {
            startPart = i + 1;
            break;
          }
          continue;
        }
        if (end === -1) {
          matchedSlash = false;
          end = i + 1;
        }
        if (code === 46) {
          if (startDot === -1) startDot = i;
          else if (preDotState !== 1) preDotState = 1;
        } else if (startDot !== -1) {
          preDotState = -1;
        }
      }
      if (end !== -1) {
        if (
          startDot === -1 ||
          preDotState === 0 ||
          (preDotState === 1 && startDot === end - 1 && startDot === startPart + 1)
        ) {
          ret.base = ret.name = stringSlice(path, startPart, end);
        } else {
          ret.name = stringSlice(path, startPart, startDot);
          ret.base = stringSlice(path, startPart, end);
          ret.ext = stringSlice(path, startDot, end);
        }
      }
      if (startPart > 0 && startPart !== rootEnd) {
        ret.dir = stringSlice(path, 0, startPart - 1);
      } else {
        ret.dir = ret.root;
      }
      return ret;
    },
  };

  posix.posix = posix;
  posix.win32 = win32;
  win32.posix = posix;
  win32.win32 = win32;

  const posixModule = { ...posix, default: posix };
  const win32Module = { ...win32, default: win32 };
  return {
    __proto__: null,
    'node:path': posixModule,
    'node:path/posix': posixModule,
    'node:path/win32': win32Module,
  };
}
