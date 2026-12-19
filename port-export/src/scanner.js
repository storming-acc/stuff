'use strict';

// Each record has start and end UTF-16 offsets and a kind. The parser also
// receives the line and column for syntax errors. See native/scanner.cc.
const Kind = { Op: 0, Word: 1, Number: 2, String: 3, Comment: 4, Escaped: 5, Long: 6, Eof: 7, Keyword: 8, Property: 9 };
let native = null;
if (process.env.PROMETHEUS_NATIVE !== '0') {
  try {
    native = require('../build/Release/scanner.node');
  } catch (error) {
    if (process.env.PROMETHEUS_NATIVE === '1' || !['MODULE_NOT_FOUND', 'ERR_DLOPEN_FAILED'].includes(error.code)) throw error;
  }
}
module.exports = { native, Kind };
