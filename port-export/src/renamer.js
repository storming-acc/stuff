'use strict';

const { native, Kind } = require('./scanner');
const { Op: OP, Word: IDENT, Number: NUM, String: STRING, Comment: COMMENT, Keyword: KW } = Kind;

const keywords = new Set('and break do else elseif end false for function if in local nil not or repeat return then true until while continue self'.split(/\s+/));

function pairs(text) {
  const result = {};
  for (const item of text.trim().split(/\s+/)) {
    const at = item.indexOf('=');
    if (at > 0) result[item.slice(0, at)] = item.slice(at + 1);
  }
  return result;
}

const libmethods = pairs(`
math.random=MathRandom math.randomseed=MathRandomSeed math.floor=MathFloor math.ceil=MathCeil math.abs=MathAbs math.clamp=MathClamp math.min=MathMin math.max=MathMax math.rad=MathRad math.deg=MathDeg math.sqrt=MathSqrt math.sin=MathSin math.cos=MathCos math.tan=MathTan math.asin=MathAsin math.acos=MathAcos math.atan=MathAtan math.atan2=MathAtan2 math.sinh=MathSinh math.cosh=MathCosh math.tanh=MathTanh math.log=MathLog math.log10=MathLog10 math.exp=MathExp math.pow=MathPow math.frexp=MathFrexp math.ldexp=MathLdexp math.modf=MathModf math.fmod=MathFmod math.noise=MathNoise math.round=MathRound math.sign=MathSign math.lerp=MathLerp math.map=MathMap math.huge=MathHuge math.pi=MathPi math.nan=MathNaN
 table.insert=TableInsert table.remove=TableRemove table.concat=TableConcat table.find=TableFind table.sort=TableSort table.unpack=TableUnpack table.pack=TablePack table.create=TableCreate table.clear=TableClear table.clone=TableClone table.freeze=TableFreeze table.isfrozen=TableIsFrozen table.maxn=TableMaxN table.move=TableMove table.foreach=TableForeach table.foreachi=TableForeachi table.getn=TableGetN
 string.format=StringFormat string.sub=StringSub string.upper=StringUpper string.lower=StringLower string.rep=StringRep string.split=StringSplit string.gsub=StringGsub string.match=StringMatch string.find=StringFind string.gmatch=StringGmatch string.len=StringLen string.byte=StringByte string.char=StringChar string.reverse=StringReverse string.pack=StringPack string.unpack=StringUnpack string.packsize=StringPackSize string.dump=StringDump
 task.wait=TaskWait task.spawn=TaskSpawn task.delay=TaskDelay task.defer=TaskDefer task.cancel=TaskCancel task.synchronize=TaskSync task.desynchronize=TaskDesync
 coroutine.create=CoroutineCreate coroutine.resume=CoroutineResume coroutine.yield=CoroutineYield coroutine.status=CoroutineStatus coroutine.wrap=CoroutineWrap coroutine.running=CoroutineRunning coroutine.isyieldable=CoroutineIsYieldable coroutine.close=CoroutineClose
 os.time=OsTime os.date=OsDate os.clock=OsClock os.difftime=OsDiffTime os.getenv=OsGetEnv
 utf8.char=Utf8Char utf8.codepoint=Utf8CodePoint utf8.len=Utf8Len utf8.offset=Utf8Offset utf8.codes=Utf8Codes utf8.graphemes=Utf8Graphemes
 bit32.band=Bit32Band bit32.bor=Bit32Bor bit32.bxor=Bit32Bxor bit32.bnot=Bit32Bnot bit32.lshift=Bit32LShift bit32.rshift=Bit32RShift bit32.arshift=Bit32ArShift bit32.lrotate=Bit32LRotate bit32.rrotate=Bit32RRotate bit32.btest=Bit32BTest bit32.extract=Bit32Extract bit32.replace=Bit32Replace bit32.countlz=Bit32CountLZ bit32.countrz=Bit32CountRZ
 debug.traceback=DebugTraceback debug.info=DebugInfo debug.getinfo=DebugGetInfo debug.profilebegin=DebugProfileBegin debug.profileend=DebugProfileEnd debug.getmemorycategory=DebugGetMemoryCategory debug.setmemorycategory=DebugSetMemoryCategory debug.resetmemorycategory=DebugResetMemoryCategory debug.upvalues=DebugUpvalues debug.getupvalue=DebugGetUpvalue debug.setupvalue=DebugSetUpvalue debug.getlocal=DebugGetLocal debug.setlocal=DebugSetLocal debug.getregistry=DebugGetRegistry debug.getmetatable=DebugGetMetatable debug.setmetatable=DebugSetMetatable debug.getfenv=DebugGetFenv debug.setfenv=DebugSetFenv debug.sethook=DebugSetHook debug.gethook=DebugGetHook debug.debug=DebugDebug debug.getuservalue=DebugGetUserValue debug.setuservalue=DebugSetUserValue
 buffer.create=BufferCreate buffer.fromstring=BufferFromString buffer.tostring=BufferToString buffer.len=BufferLen buffer.copy=BufferCopy buffer.fill=BufferFill buffer.readi8=BufferReadI8 buffer.readu8=BufferReadU8 buffer.readi16=BufferReadI16 buffer.readu16=BufferReadU16 buffer.readi32=BufferReadI32 buffer.readf32=BufferReadF32 buffer.readf64=BufferReadF64 buffer.writei8=BufferWriteI8 buffer.writeu8=BufferWriteU8 buffer.writei16=BufferWriteI16 buffer.writeu16=BufferWriteU16 buffer.writei32=BufferWriteI32 buffer.writef32=BufferWriteF32 buffer.writef64=BufferWriteF64
 vector.create=VectorCreate vector.magnitude=VectorMagnitude vector.normalize=VectorNormalize vector.cross=VectorCross vector.dot=VectorDot vector.angle=VectorAngle vector.floor=VectorFloor vector.ceil=VectorCeil vector.abs=VectorAbs vector.sign=VectorSign vector.clamp=VectorClamp vector.min=VectorMin vector.max=VectorMax vector.zero=VectorZero vector.one=VectorOne vector.xAxis=VectorXAxis vector.yAxis=VectorYAxis vector.zAxis=VectorZAxis
 json.encode=JsonEncode json.decode=JsonDecode
 bit.band=BitBand bit.bor=BitBor bit.bxor=BitBxor bit.bnot=BitBnot bit.lshift=BitLShift bit.rshift=BitRShift bit.arshift=BitArShift bit.rol=BitRol bit.ror=BitRor bit.bswap=BitBswap bit.tohex=BitToHex
`);

const globalfunctions = pairs(`
pcall=PcallOk xpcall=XpcallOk assert=Asserted type=TypeName typeof=TypeName tostring=ToString tonumber=ToNumber ipairs=IPairsIterator pairs=PairsIterator next=NextItem select=Selected unpack=Unpacked rawget=RawValue rawset=RawTable rawequal=RawEqual rawlen=RawLength getmetatable=Metatable setmetatable=WithMetatable newproxy=NewProxy require=Module collectgarbage=Collected loadstring=LoadedFunction load=LoadedFunction getfenv=GetFenv setfenv=SetFenv getgenv=GetGenv getsenv=GetScriptEnv getrenv=GetRobloxEnv getreg=GetRegistry getmenv=GetModuleEnv error=ErrorMessage tick=Tick time=Time elapsedTime=ElapsedTime wait=Elapsed spawn=Thread delay=Thread settings=Settings stats=Stats print=Printed warn=Warned IsA=IsType writefile=WriteFile readfile=ReadFile appendfile=AppendFile makefolder=MakeFolder delfile=DeleteFile delfolder=DeleteFolder listfiles=ListFiles isfile=IsFile isfolder=IsFolder loadfile=LoadFile dofile=DoFile getupvalue=GetUpvalue getupvalues=GetUpvalues setupvalue=SetUpvalue upvalues=Upvalues getrawmetatable=GetRawMetatable setrawmetatable=SetRawMetatable hookfunction=HookFunction hookmetamethod=HookMetamethod getnamecallmethod=GetNamecallMethod setnamecallmethod=SetNamecallMethod checkcaller=CheckCaller islclosure=IsLClosure iscclosure=IsCClosure newcclosure=NewCClosure clonefunction=CloneFunction restorefunction=RestoreFunction getfunctionhash=GetFunctionHash getconstant=GetConstant getconstants=GetConstants getgc=GetGC getinstances=GetInstances getnilinstances=GetNilInstances getscripts=GetScripts getloadedmodules=GetLoadedModules getrunningscripts=GetRunningScripts fireclickdetector=FireClickDetector firetouchinterest=FireTouchInterest fireproximityprompt=FireProximityPrompt firesignal=FireSignal getconnections=GetConnections getcustomasset=GetCustomAsset getcallbackvalue=GetCallbackValue getrenderstepped=GetRenderStepped getheartbeat=GetHeartbeat getstepped=GetStepped identifyexecutor=IdentifyExecutor getexecutorname=GetExecutorName getscriptbytecode=GetScriptBytecode getscripthash=GetScriptHash getscriptclosure=GetScriptClosure getscriptfromthread=GetScriptFromThread request=Request httprequest=HttpRequest synrequest=SynRequest setclipboard=SetClipboard toclipboard=ToClipboard mouse1click=Mouse1Click mouse1press=Mouse1Press mouse1release=Mouse1Release mouse2click=Mouse2Click mouse2press=Mouse2Press mouse2release=Mouse2Release mousemoveabs=MouseMoveAbs mousemoverel=MouseMoveRel mousescroll=MouseScroll getmouseposition=GetMousePosition getmousestate=GetMouseState keypress=KeyPress keyrelease=KeyRelease keytap=KeyTap iskeydown=IsKeyDown iskeypressed=IsKeyPressed getrenderproperty=GetRenderProperty setrenderproperty=SetRenderProperty setfflag=SetFFlag getfflag=GetFFlag getthreadidentity=GetThreadIdentity setthreadidentity=SetThreadIdentity getidentity=GetIdentity setidentity=SetIdentity getcallingscript=GetCallingScript decompile=Decompile setreadonly=SetReadOnly isreadonly=IsReadOnly isexecutorclosure=IsExecutorClosure isexecutor=IsExecutor getactors=GetActors gethui=GetHui getimmersivemode=GetImmersiveMode setimmersivemode=SetImmersiveMode isrenderobj=IsRenderObj cleardrawcache=ClearDrawCache drawingnew=DrawingNew getscriptsource=GetScriptSource getmenv2=GetModuleEnv2 getscriptthread=GetScriptThread getthreads=GetThreads getproperties=GetProperties getattributes=GetAttributes getsignals=GetSignals getprotos=GetProtos getupvals=GetUpvalues getrawproperty=GetRawProperty setrawproperty=SetRawProperty gethiddenproperty=GetHiddenProperty sethiddenproperty=SetHiddenProperty setcallbackvalue=SetCallbackValue writecustomasset=WriteCustomAsset
`);

const methodnames = pairs(`
Wait=Elapsed Connect=Connection Once=Connection ConnectParallel=Connection Clone=Clone Destroy=Destroyed ClearAllChildren=Cleared GetChildren=Children GetDescendants=Descendants GetPlayers=PlayerList GetTagged=Tagged GetInstanceAddedSignal=Signal GetInstanceRemovedSignal=Signal GetDataStore=DataStore GetOrderedDataStore=OrderedDataStore GetGlobalDataStore=GlobalDataStore GetCollisionGroupId=GroupId GetCollisionGroupName=GroupName CreatePath=Path Create=Created CreateWindow=Window JSONEncode=Json JSONDecode=Decoded HttpGetAsync=Response HttpPostAsync=Response HttpGet=Response HttpPost=Response PostAsync=Response RequestAsync=Response GenerateGUID=Guid GetAsync=Value SetAsync=Value UpdateAsync=Value IncrementAsync=Value Kick=Kicked GetMouse=Mouse GetPropertyChangedSignal=Signal GetAttributeChangedSignal=Signal GetAttribute=Value SetAttribute=Attribute GetPivot=Pivot PivotTo=Pivot GetFullName=FullName GetDebugId=DebugId FindFirstAncestor=Ancestor FindFirstAncestorOfClass=Ancestor FindFirstAncestorWhichIsA=Ancestor IsA=IsType AddTag=Tag RemoveTag=Tag HasTag=HasTag GetTags=Tags WaitForChild=Child FindFirstChild=Child FindFirstChildOfClass=Child FindFirstChildWhichIsA=Child SetPrimaryPartCFrame=Pivot GetPrimaryPartCFrame=Pivot MoveTo=Pivot LoadCharacter=Character LoadCharacterWithHumanoidDescription=Character GetRankInGroup=Rank GetRoleInGroup=Role IsInGroup=IsInGroup IsFriendsWith=IsFriend GetFriendsAsync=Friends GetUserIdFromNameAsync=UserId GetNameFromUserIdAsync=UserName GetUserThumbnailAsync=Thumbnail GetProductInfo=ProductInfo UserOwnsGamePassAsync=OwnsGamePass PromptGamePassPurchase=Prompt PromptProductPurchase=Prompt PromptPurchase=Prompt GetDeveloperProductsAsync=Products GetStorePages=Pages GetService=Service
`);

const signalparams = {
  playeradded: ['Player'], playerremoving: ['Player'], characteradded: ['Character'], characterremoving: ['Character'], characterappearanceloaded: ['Character'],
  inputbegan: ['Input', 'GameProcessed'], inputended: ['Input', 'GameProcessed'], inputchanged: ['Input', 'GameProcessed'],
  touchstarted: ['Touch', 'GameProcessed'], touchended: ['Touch', 'GameProcessed'], touchmoved: ['Touch', 'GameProcessed'], touchtap: ['TouchPositions', 'GameProcessed'],
  heartbeat: ['DeltaTime'], renderstepped: ['DeltaTime'], stepped: ['Time', 'DeltaTime'], touched: ['Hit'], childadded: ['Child'], childremoved: ['Child'],
  descendantadded: ['Descendant'], descendantremoving: ['Descendant'], ancestrychanged: ['Child', 'Parent'], attributechanged: ['Property'], changed: ['Property'],
  healthchanged: ['Health'], statechanged: ['OldState', 'NewState'], running: ['Speed'], swimming: ['Speed'], climbing: ['Speed'], triggered: ['Player'],
  triggerended: ['Player'], mouseclick: ['Player'], rightmouseclick: ['Player'], mousehoverenter: ['Player'], mousehoverleave: ['Player'],
  onserverevent: ['Player'], onserverinvoke: ['Player'], focuslost: ['EnterPressed', 'InputObject'], dragstart: ['Player', 'CursorRay', 'ViewFrame'],
  dragcontinue: ['Player', 'CursorRay', 'ViewFrame'], dragend: ['Player'],
};

const singularmap = {
  PlayerList: 'Player', Players: 'Player', Children: 'Child', Descendants: 'Descendant', Tags: 'Tag', Tagged: 'TaggedInstance', Products: 'Product', Pages: 'Page',
  Friends: 'Friend', ListFiles: 'FilePath', GetConnections: 'Connection', GetInstances: 'Inst', GetNilInstances: 'NilInst', GetScripts: 'ScriptObj',
  GetRunningScripts: 'RunningScript', GetLoadedModules: 'LoadedModule', GetGC: 'GcObj', GetActors: 'Actor', GetThreads: 'ThreadObj', GetPlayingAnimationTracks: 'AnimationTrack',
  GetConnectedParts: 'ConnectedPart', GetJoints: 'Joint', GetAttributes: 'AttributeValue', GetProperties: 'PropertyValue',
};

const genericUrlSegments = new Set('http https www com org net io gg me dev menu xyz github githubusercontent raw gist gitlab bitbucket pastebin hastebin paste sirius luarmor api cdn main master heads refs tags blob tree releases release latest download downloads source src dist build out bin lib library init index loader load script scripts client server shared modules module packages package assets files file v1 v2 v3 v4 lua luau txt json addons addon plugins'.split(/\s+/));
const reValidIdent = /^[A-Za-z_]\w*$/;
const rePlaceholder1 = /^[a-zA-Z]{1,3}\d+[a-zA-Z0-9_]*$/;
const rePlaceholder2 = /^_*(?:[a-zA-Z]_[a-zA-Z]_?\d+|[a-zA-Z]\d*_\d+|(?:var|arg|upval|func|tbl|tmp|local|param|reg|slot|const|idx|val)_?\d+)$/;
const reUrl = /https?:\/\/([^\s"'`<>\)\]]+)/i;
const reUrlExt = /\.(?:luau|lua|txt|json|min|js)+$/i;
const reNonAlnum = /[^A-Za-z0-9_\-]/g;
const reVerNum = /^v?\d+(?:\.\d+)*$/i;

function normalizeClassName(name) {
  if (name && !/[\s_-]/.test(name)) return name[0].toUpperCase() + name.slice(1);
  return String(name || '').split(/[\s_-]+/).filter(Boolean).map(item => item[0].toUpperCase() + item.slice(1)).join('');
}

function validIdentifier(value) {
  return reValidIdent.test(value || '');
}

function safeIdent(value) {
  if (!value || !validIdentifier(value) || keywords.has(String(value).toLowerCase())) return null;
  return value;
}

function isPlaceholder(name) {
  if (!name || name === '_') return false;
  return rePlaceholder1.test(name) || rePlaceholder2.test(name);
}

function camel(value) {
  return value ? value[0].toLowerCase() + value.slice(1) : value;
}

function joinSuffix(base, number) {
  return /\d$/.test(base) ? `${base}_${number}` : `${base}${number}`;
}

function inferFromUrl(text) {
  const match = reUrl.exec(text);
  if (!match) return null;
  const body = match[1].split('?')[0].split('#')[0].replace(/[\/.,;:!\)\]}"']+$/, '');
  if (!body.includes('/')) return null;
  const [host, ...pathParts] = body.split('/');
  const cleaned = pathParts.filter(Boolean).map(item => item.replace(reUrlExt, '').replace(reNonAlnum, '')).filter(Boolean);
  if (!cleaned.length) return null;
  const hostLower = host.toLowerCase();
  const gitHost = ['github', 'githubusercontent', 'gitlab', 'bitbucket'].some(item => hostLower.includes(item));
  if (gitHost && cleaned.length >= 2) {
    for (let index = cleaned.length - 1; index >= 2; index -= 1) {
      const item = cleaned[index];
      const lower = item.toLowerCase();
      if (!genericUrlSegments.has(lower) && !/^\d+$/.test(item) && !reVerNum.test(lower)) return safeIdent(normalizeClassName(item));
    }
    if (!genericUrlSegments.has(cleaned[1].toLowerCase()) && !/^\d+$/.test(cleaned[1])) return safeIdent(normalizeClassName(cleaned[1]));
    if (!genericUrlSegments.has(cleaned[0].toLowerCase()) && !/^\d+$/.test(cleaned[0])) return safeIdent(normalizeClassName(cleaned[0]));
  }
  for (let index = cleaned.length - 1; index >= 0; index -= 1) {
    const item = cleaned[index];
    const lower = item.toLowerCase();
    if (!genericUrlSegments.has(lower) && !/^\d+$/.test(item) && !reVerNum.test(lower)) return safeIdent(normalizeClassName(item));
  }
  return null;
}

function readLongBracket(text, index) {
  if (index + 1 >= text.length || text[index] !== '[') return -1;
  let cursor = index + 1;
  let equals = 0;
  while (cursor < text.length && text[cursor] === '=') { equals += 1; cursor += 1; }
  if (text[cursor] !== '[') return -1;
  const close = `]${'='.repeat(equals)}]`;
  const end = text.indexOf(close, cursor + 1);
  return end < 0 ? text.length : end + close.length;
}

function scanBacktick(text, start) {
  let index = start + 1;
  while (index < text.length) {
    if (text[index] === '\\') { index += 2; continue; }
    if (text[index] === '`') return ['done', index + 1];
    if (text[index] === '{') return ['interp', index + 1];
    index += 1;
  }
  return ['done', text.length];
}

function stripComments(text) {
  if (!text.includes('--')) return text;
  const output = [];
  let index = 0;
  while (index < text.length) {
    const ch = text[index];
    if (ch === '"' || ch === "'" || ch === '`') {
      const quote = ch;
      const start = index;
      index += 1;
      while (index < text.length && text[index] !== quote) {
        if (text[index] === '\\' && index + 1 < text.length) index += 2;
        else if (quote !== '`' && text[index] === '\n') break;
        else index += 1;
      }
      if (index < text.length && text[index] === quote) index += 1;
      output.push(text.slice(start, index));
      continue;
    }
    if (ch === '-' && text[index + 1] === '-') {
      const longEnd = readLongBracket(text, index + 2);
      if (longEnd >= 0) index = longEnd;
      else {
        const end = text.indexOf('\n', index);
        index = end < 0 ? text.length : end;
      }
      continue;
    }
    if (ch === '[') {
      const longEnd = readLongBracket(text, index);
      if (longEnd >= 0) { output.push(text.slice(index, longEnd)); index = longEnd; continue; }
    }
    output.push(ch);
    index += 1;
  }
  return output.join('');
}

function digit(c) {
  return c >= 48 && c <= 57;
}

function letter(c) {
  return c === 95 || (c | 32) >= 97 && (c | 32) <= 122;
}

function wordChar(c) {
  return letter(c) || digit(c);
}

function startsWithName(value, name) {
  return value.startsWith(name) && !wordChar(value.charCodeAt(name.length));
}

const beforeIf = new Set(['=', ',', '(', '[', '{', 'return', 'and', 'or', 'not', 'elseif', 'then', 'else', '+', '-', '*', '/', '..']);

// All ranges are half-open token intervals. Reuse the original lexer here:
// strings, long comments and nested calls don't need another character scan.
function statementEnd(tokens, code, separator, commas) {
  let depth = 0, blocks = 0, conditional = 0, interpolation = 0;
  let awaitingDo = false, previous = '=';
  for (let i = separator + 1; i < tokens.length; i++) {
    const word = tokens.value[i];
    if (!depth && !blocks && !interpolation) {
      const last = tokens.end(i - 1);
      if (tokens.start(i) > last && code.slice(last, tokens.start(i)).includes('\n')) return i;
    }
    const kind = tokens.kind(i);
    if (kind === STRING) {
      if (word.startsWith('}')) interpolation--;
      if ((word.startsWith('`') || word.startsWith('}')) && word.endsWith('{')) interpolation++;
      previous = 'str';
      continue;
    }
    if (interpolation) continue;
    if (kind === COMMENT) {
      if (!depth && !blocks && !/^--\[=*\[/.test(word)) return i;
      continue;
    }
    if (kind === OP) {
      if ('([{'.includes(word)) depth++;
      else if (')]}'.includes(word)) {
        if (!depth) return i;
        depth--;
      } else if (!depth) {
        if (word === ';' && !blocks) return i;
        if (word === ',' && commas) commas.push(i);
      }
    } else if (kind === NUM && !depth && !blocks && word.includes('.')) {
      // The tolerant lexer keeps runs like `1..v1` and `2.end` opaque.
      // Inference, unlike emission, must still respect statement boundaries
      // inside these runs. Keep original offsets for the lossless rewrite.
      const stop = word.search(/\.(?:end|until|if|for|while|do|repeat|local|return|break|continue)\b/);
      if (stop >= 0) {
        (tokens.rhsEnds ??= new Map()).set(i, tokens.start(i) + stop + 1);
        return i + 1;
      }
    } else if (kind === KW && !depth) {
      switch (word) {
        case 'function': blocks++; break;
        case 'if':
          if (beforeIf.has(previous)) conditional++;
          else if (!blocks) return i;
          else blocks++;
          break;
        case 'for': case 'while':
          if (!blocks) return i;
          awaitingDo = true;
          blocks++;
          break;
        case 'do':
          if (!blocks) return i;
          if (awaitingDo) awaitingDo = false;
          else blocks++;
          break;
        case 'repeat':
          if (!blocks) return i;
          blocks++;
          break;
        case 'else':
          if (!blocks && conditional) conditional--;
          else if (!blocks) return i;
          break;
        case 'elseif':
          if (!blocks && !conditional) return i;
          break;
        case 'end': case 'until':
          if (!blocks) return i;
          blocks--;
          break;
        case 'local': case 'return': case 'break': case 'continue':
          if (!blocks) return i;
      }
    }
    previous = word;
  }
  return tokens.length;
}

// Only record outer operators and bracket pairs. Adjacent calls and indexes
// can then be peeled from the right without rescanning every shorter prefix.
function inspect(value, offset, pairs) {
  const result = {
    open: -1, prior: null,
    or: null, and: null, binary: null, if: -1, then: -1, elseif: -1, else: -1,
  };
  const operators = /["'`()[\]{}+*\/%^\-]|\.\.(?!\.)|\b(?:and|or|if|then|elseif|else)\b/g;
  let depth = 0, open = -1;
  const nested = pairs && [];
  let match;
  while ((match = operators.exec(value))) {
    const word = match[0], at = match.index;
    if (word === '"' || word === "'" || word === '`') {
      let index = at + 1;
      while (index < value.length && value[index] !== word) {
        if (value[index] === '\\') index += 2;
        else if (word !== '`' && value[index] === '\n') break;
        else index++;
      }
      operators.lastIndex = index + 1;
    } else if (word === '[' || word === '(' || word === '{') {
      if (word === '[') {
        const end = readLongBracket(value, at);
        if (end >= 0) { operators.lastIndex = end; continue; }
      }
      if (!depth) open = at;
      // The first scan of a long expression records bracket pairs. Later
      // scans of individual operands can jump over complete subexpressions.
      const close = pairs?.get(offset + at);
      if (close === undefined || close >= offset + value.length) {
        if (nested) nested[depth] = offset + at;
        depth++;
        continue;
      }
      operators.lastIndex = close - offset + 1;
      if (!depth) recordPair(result, value, open, close - offset);
    } else if (word === ']' || word === ')' || word === '}') {
      if (!depth) continue;
      if (pairs) pairs.set(nested[depth - 1], offset + at);
      if (--depth === 0) recordPair(result, value, open, at);
    } else if (!depth) {
      if (word === 'or' || word === 'and') {
        (result[word] ??= []).push(at);
      } else if (word.length > 1 && word !== '..') {
        if (result[word] === -1) result[word] = at;
      } else {
        if (word === '-') {
          let prev = at - 1;
          while (prev >= 0 && ' \t\r\n'.includes(value[prev])) prev--;
          if (prev < 0 || !/[\w)\]}"'`]/.test(value[prev])) continue;
        }
        (result.binary ??= []).push(at);
      }
    }
  }
  return result;
}

function recordPair(top, value, open, close) {
  if (close === value.length - 1) top.open = open;
  else if (value.endsWith(']') || value.endsWith(')')) (top.prior ??= new Map()).set(close, open);
}

function singularizeIndexed(name) {
  if (!name) return name;
  const base = name.replace(/_?\d+$/, '');
  if (Object.prototype.hasOwnProperty.call(singularmap, base)) return singularmap[base];
  if (base.endsWith('List') && base.length > 4) return base.slice(0, -4);
  if (base.endsWith('ies') && base.length > 4) return `${base.slice(0, -3)}y`;
  if (base.endsWith('s') && !base.endsWith('ss') && base.length > 3) return base.slice(0, -1);
  return name;
}

// Queue a whole operator chain in reverse preference order. "x and y"
// prefers y; "x or y" and arithmetic prefer x. The pending ranges use
// offsets in one string, not a series of ever shorter, rescanned suffixes.
function queueOperands(value, offset, top, pending) {
  const cuts = top.or || top.and || top.binary;
  const backwards = cuts === top.and;
  const width = at => value[at] === 'a' ? 3 : value[at] === 'o' || value[at] === '.' ? 2 : 1;
  if (cuts === top.binary && (!cuts[0] || cuts[0] + width(cuts[0]) >= value.length)) return false;
  let count = 1;
  while (count < cuts.length) {
    const at = cuts[count];
    // Don't split operators belonging to an unparenthesized Luau conditional
    // or reinterpret a second slash in floor division as a separate operand.
    if (top.then >= 0 && at >= top.if) break;
    if (!backwards && (at === cuts[count - 1] + width(cuts[count - 1]) || at + width(at) === value.length)) break;
    count++;
  }
  let edge = backwards ? 0 : value.length;
  for (let i = 0; i < count; i++) {
    const at = cuts[backwards ? i : count - 1 - i];
    if (backwards) pending.push(offset + edge, offset + at);
    else pending.push(offset + at + width(at), offset + edge);
    edge = backwards ? at + width(at) : at;
  }
  if (backwards) pending.push(offset + edge, offset + value.length);
  else pending.push(offset, offset + edge);
  return true;
}

function inferName(expression) {
  const text = stripComments(expression);
  const pending = [0, text.length];
  const pairs = text.length > 512 ? new Map() : null;
  const hasUrl = /https?:\/\//i.test(text);
  while (pending.length) {
    const end = pending.pop();
    let value = text.slice(pending.pop(), end).trimStart();
    const offset = end - value.length;
    value = value.trimEnd();
    while (value.endsWith(';')) value = value.slice(0, -1).trimEnd();
    if (!value) continue;
    if (hasUrl) {
      const hint = inferFromUrl(value);
      if (hint) return hint;
    }
    if (validIdentifier(value)) {
      if (keywords.has(value.toLowerCase())) continue;
      return value[0].toUpperCase() + value.slice(1);
    }
    if (/^-?\d+(?:\.\d+)?$/.test(value)) continue;
    const top = inspect(value, offset, pairs);
    if (top.open === 0 && value.startsWith('(') && value.endsWith(')')) {
      pending.push(offset + 1, offset + value.length - 1);
      continue;
    }
    if (top.then >= 0 && top.if === 0) {
      const split = top.elseif > top.then ? top.elseif : top.else;
      if (split > top.then) {
        pending.push(offset + split + (split === top.elseif ? 6 : 4), offset + value.length);
        pending.push(offset + top.then + 4, offset + split);
        continue;
      }
    }
    if ((top.or || top.and || top.binary) && queueOperands(value, offset, top, pending)) continue;
    const prefix = /^(?:#\s*|-(?![-\d])\s*|not\b\s*)+/.exec(value);
    if (prefix) {
      pending.push(offset + prefix[0].length, offset + value.length);
      continue;
    }
    const hint = inferAtom(value, top);
    if (hint) return hint;
  }
  return null;
}

function inferAtom(value, top) {
  if (/^function\s*\(/.test(value)) return 'Func';
  let match = /^["']([A-Za-z_][A-Za-z0-9_]*)["']\s*$/.exec(value);
  if (match) return safeIdent(normalizeClassName(match[1]));
  let hadArrayIndex = false, open = top.open;
  while (open > 0 && value.endsWith(']')) {
    const inside = value.slice(open + 1, -1).trim();
    if (/^["'][A-Za-z_][A-Za-z0-9_]*["']$/.test(inside)) break;
    value = value.slice(0, open).trim();
    hadArrayIndex = true;
    open = top.prior?.get(value.length - 1) ?? -1;
  }
  while (open > 0 && value.endsWith(')')) {
    const callee = value.slice(0, open).trimEnd();
    if (!callee.endsWith(')')) break;
    value = callee;
    open = top.prior?.get(value.length - 1) ?? -1;
  }
  const finalize = result => {
    if (!result) return null;
    return safeIdent(hadArrayIndex ? singularizeIndexed(result) : result);
  };
  if (value.endsWith(')')) {
    if (open === 0) return finalize(inferName(value.slice(1, -1)));
    if (open > 0) {
      const callee = value.slice(0, open).trim();
      const args = value.slice(open + 1, -1).trim();
      if (/(?:^|[.:]\s*)GetService$/.test(callee)) {
        const arg = /^["']([^"']+)["']/.exec(args);
        if (arg) return finalize(normalizeClassName(arg[1]));
      }
      if (/^(?:Instance|Drawing)\s*\.\s*new$/.test(callee)) {
        const arg = /^["']([^"']+)["']/.exec(args);
        if (arg) return finalize(normalizeClassName(arg[1]));
      }
      const find = /[.:]\s*(WaitForChild|FindFirstChild|FindFirstChildOfClass|FindFirstChildWhichIsA)$/.exec(callee);
      if (find) {
        const arg = /^["']([^"']+)["']/.exec(args);
        if (arg) {
          let name = normalizeClassName(arg[1]);
          if (keywords.has(name.toLowerCase())) name += 'Child';
          return finalize(name);
        }
      }
      const dataType = /^([A-Z][A-Za-z0-9_]*)\s*\.\s*([A-Za-z_]\w*)$/.exec(callee);
      if (dataType) {
        const name = dataType[2] === 'new' || dataType[2].startsWith('from') || dataType[2].startsWith('look') || ['Angles', 'identity'].includes(dataType[2]) ? dataType[1] : normalizeClassName(dataType[2]);
        return finalize(name);
      }
      const library = /^([a-z_]\w*)\s*\.\s*([a-zA-Z_]\w*)$/.exec(callee);
      if (library) {
        const key = `${library[1]}.${library[2]}`;
        if (libmethods[key]) return finalize(libmethods[key]);
        if (globalfunctions[library[2]]) return finalize(globalfunctions[library[2]]);
        return finalize(normalizeClassName(library[2]));
      }
      const functionCall = /^([A-Za-z_]\w*)$/.exec(callee);
      if (functionCall) return finalize(globalfunctions[functionCall[1]] || functionCall[1]);
      const method = /[.:]\s*([A-Za-z_]\w*)$/.exec(callee);
      if (method) {
        if (method[1] === 'Wait') {
          if (/CharacterAdded\s*:\s*Wait$/.test(callee)) return finalize('Character');
          if (/PlayerAdded\s*:\s*Wait$/.test(callee)) return finalize('Player');
          if (/ChildAdded\s*:\s*Wait$/.test(callee)) return finalize('Child');
        }
        return finalize(methodnames[method[1]] || normalizeClassName(method[1]));
      }
    }
  }
  match = /^Enum\s*\.\s*([A-Za-z_]\w*)\s*\.\s*([A-Za-z_]\w*)\s*$/.exec(value);
  if (match) return finalize(match[2].length <= 1 || keywords.has(match[2].toLowerCase()) ? match[1] + match[2] : match[2]);
  match = /^([A-Z][A-Za-z0-9_]*)\s*\.\s*([A-Za-z_]\w*)\s*$/.exec(value);
  if (match) return finalize(normalizeClassName(match[2]));
  match = /^([a-z_]\w*)\s*\.\s*([a-zA-Z_]\w*)\s*$/.exec(value);
  if (match && libmethods[`${match[1]}.${match[2]}`]) return finalize(libmethods[`${match[1]}.${match[2]}`]);
  match = /\.\s*([A-Za-z_][A-Za-z0-9_]*)\s*$/.exec(value);
  if (match) {
    let name = match[1][0].toLowerCase() === match[1][0] ? match[1][0].toUpperCase() + match[1].slice(1) : match[1];
    if (keywords.has(name.toLowerCase())) name += 'Prop';
    return finalize(name);
  }
  match = /\[\s*["']([A-Za-z_][A-Za-z0-9_]*)["']\s*\]\s*$/.exec(value);
  if (match) {
    let name = match[1][0].toLowerCase() === match[1][0] ? match[1][0].toUpperCase() + match[1].slice(1) : match[1];
    if (keywords.has(name.toLowerCase())) name += 'Field';
    return finalize(name);
  }
  match = /^([A-Za-z_]\w*)\s*$/.exec(value);
  if (match && !keywords.has(match[1].toLowerCase())) {
    const name = match[1][0].toLowerCase() === match[1][0] ? match[1][0].toUpperCase() + match[1].slice(1) : match[1];
    return finalize(name);
  }
  return null;
}

// Both scanners write triples into a flat buffer: start, end, kind. Keep the
// strings separately so the renamer never needs to allocate a JS object for
// every punctuation mark, whitespace boundary and identifier in a large file.
class Tokens {
  constructor(code) {
    const spans = native?.luau(code);
    const data = spans ?? scanJS(code);
    this.data = data;
    this.length = data.length / 3;
    this.value = new Array(this.length);
    for (let i = 0, at = 0; i < this.length; i++, at += 3) {
      this.value[i] = code.slice(data[at], data[at + 1]);
    }
    if (!spans) classifyWords(this);
  }
  start(i) { return this.data[3 * i]; }
  end(i) { return this.data[3 * i + 1]; }
  // Members and table keys are identifiers, but not binding references.
  kind(i) {
    const kind = this.data[3 * i + 2];
    return kind === Kind.Property ? IDENT : kind;
  }
  reference(i) { return this.data[3 * i + 2] === IDENT; }
}

// Preserve the object-based public API for callers inspecting individual tokens.
const tokenTypes = { [OP]: 'op', [IDENT]: 'ident', [KW]: 'kw', [STRING]: 'string', [COMMENT]: 'comment', [NUM]: 'num' };
function tokenize(code) {
  const tokens = new Tokens(code);
  return tokens.value.map((value, i) => ({
    type: tokenTypes[tokens.kind(i)], value, start: tokens.start(i), end: tokens.end(i),
  }));
}

function scanJS(code) {
  let data = new Uint32Array(Math.min(code.length, 65536) * 3);
  let size = 0;
  const emit = (start, end, kind) => {
    if (size === data.length) {
      const grown = new Uint32Array(size * 2);
      grown.set(data);
      data = grown;
    }
    data[size++] = start;
    data[size++] = end;
    data[size++] = kind;
  };
  let index = 0;
  const interpolation = [];
  while (index < code.length) {
    const ch = code[index];
    const c = code.charCodeAt(index);
    if (c === 32 || c >= 9 && c <= 13 || c >= 128 && /\s/.test(ch)) { index++; continue; }
    if (ch === '-' && code[index + 1] === '-') {
      const start = index;
      const longEnd = readLongBracket(code, index + 2);
      if (longEnd >= 0) index = longEnd;
      else { const end = code.indexOf('\n', index); index = end < 0 ? code.length : end; }
      emit(start, index, COMMENT);
      continue;
    }
    if (ch === '"' || ch === "'") {
      const start = index;
      const quote = ch;
      index += 1;
      while (index < code.length && code[index] !== quote) {
        if (code[index] === '\\' && index + 1 < code.length) index += 2; else if (code[index] === '\n') break; else index += 1;
      }
      if (index < code.length && code[index] === quote) index += 1;
      emit(start, index, STRING);
      continue;
    }
    if (ch === '`') {
      const [kind, stop] = scanBacktick(code, index);
      emit(index, stop, STRING);
      index = stop;
      if (kind === 'interp') interpolation.push(0);
      continue;
    }
    if (ch === '{') {
      if (interpolation.length) interpolation[interpolation.length - 1] += 1;
      emit(index, index + 1, OP);
      index += 1;
      continue;
    }
    if (ch === '}') {
      if (interpolation.length && interpolation[interpolation.length - 1] === 0) {
        interpolation.pop();
        const [kind, stop] = scanBacktick(code, index);
        emit(index, stop, STRING);
        index = stop;
        if (kind === 'interp') interpolation.push(0);
        continue;
      }
      if (interpolation.length) interpolation[interpolation.length - 1] -= 1;
      emit(index, index + 1, OP);
      index += 1;
      continue;
    }
    if (ch === '[') {
      const longEnd = readLongBracket(code, index);
      if (longEnd >= 0) { emit(index, longEnd, STRING); index = longEnd; continue; }
    }
    if (letter(c)) {
      const start = index;
      index += 1;
      while (wordChar(code.charCodeAt(index))) index++;
      emit(start, index, IDENT);
      continue;
    }
    if (digit(c) || (ch === '.' && digit(code.charCodeAt(index + 1)))) {
      const start = index;
      index += 1;
      while (wordChar(code.charCodeAt(index)) || code[index] === '.') index++;
      emit(start, index, NUM);
      continue;
    }
    emit(index, index + 1, OP);
    index += 1;
  }
  return data.subarray(0, size);
}

function prevNonComment(tokens, index) {
  let cursor = index - 1;
  while (cursor >= 0 && tokens.kind(cursor) === COMMENT) cursor -= 1;
  return cursor;
}

function nextNonComment(tokens, index) {
  let cursor = index + 1;
  while (cursor < tokens.length && tokens.kind(cursor) === COMMENT) cursor += 1;
  return cursor;
}

function isDotOrColonAccess(tokens, index) {
  const previous = prevNonComment(tokens, index);
  if (previous < 0) return false;
  if (tokens.kind(previous) !== OP || !'.:'.includes(tokens.value[previous])) return false;
  if (tokens.value[previous] === '.') {
    const before = prevNonComment(tokens, previous);
    if (before >= 0 && tokens.value[before] === '.' && tokens.end(before) === tokens.start(previous)) return false;
  }
  return true;
}

// Index lexical scopes by opening token. A repeat scope extends through its
// condition. Expression-if branches, unlike statement-if, do not open scopes.
function indexScopes(tokens, code) {
  const ends = new Uint32Array(tokens.length);
  const stack = [], actions = [];
  let awaitingDo = false;
  for (let i = 0; i < tokens.length; i++) {
    if (tokens.kind(i) !== KW) continue;
    const word = tokens.value[i];
    if (word === 'local' || word === 'function' || word === 'for') actions.push(i);
    if (word === 'for' || word === 'while') {
      awaitingDo = true;
      stack.push({ kind: word, start: i });
    } else if (word === 'do' && awaitingDo) {
      awaitingDo = false;
    } else if (word === 'do' || word === 'function' || word === 'repeat') {
      stack.push({ kind: word, start: i });
    } else if (word === 'if') {
      const prev = prevNonComment(tokens, i);
      const expression = prev >= 0 && (
        tokens.kind(prev) === OP && '=,([]{+-*/%^<>~'.includes(tokens.value[prev]) ||
        tokens.kind(prev) === KW && ['return', 'and', 'or', 'not', 'elseif', 'then', 'else', 'while', 'until', 'in'].includes(tokens.value[prev])
      );
      stack.push({ kind: expression ? 'expr_if' : 'if', start: i });
    } else if (word === 'else' || word === 'elseif') {
      const branch = stack.at(-1);
      if (branch?.kind === 'expr_if' && word === 'else') stack.pop();
      else if (branch?.kind === 'if') {
        ends[branch.start] = i;
        branch.start = i;
      }
    } else if (word === 'end' || word === 'until') {
      while (stack.at(-1)?.kind === 'expr_if') stack.pop();
      if (stack.length) ends[stack.pop().start] = word === 'end' ? i : statementEnd(tokens, code, i);
    }
  }
  const scopeAt = new Array(tokens.length);
  let current = { end: tokens.length, parent: null };
  for (let i = 0; i < tokens.length; i++) {
    while (current.end <= i) current = current.parent;
    if (ends[i]) current = { end: ends[i], parent: current };
    scopeAt[i] = current;
  }
  return { scopeAt, actions };
}

// JS fallback for the native scanner's keyword, field and table-key classification.
function classifyWords(tokens) {
  const brackets = [];
  for (let i = 0; i < tokens.length; i++) {
    const word = tokens.value[i];
    if (tokens.kind(i) === OP) {
      if ('([{'.includes(word)) brackets.push(word);
      else if (')]}'.includes(word)) brackets.pop();
    } else if (tokens.kind(i) === IDENT) {
      if (keywords.has(word)) {
        tokens.data[i * 3 + 2] = KW;
        continue;
      }
      let field = isDotOrColonAccess(tokens, i);
      if (!field && brackets[brackets.length - 1] === '{') {
        const previous = prevNonComment(tokens, i);
        const next = nextNonComment(tokens, i);
        field = previous >= 0 && '{,;'.includes(tokens.value[previous]) && tokens.value[next] === '=' &&
          tokens.value[nextNonComment(tokens, next)] !== '=';
      }
      if (field) tokens.data[i * 3 + 2] = Kind.Property;
    }
  }
}

function skipTypeAnnotation(tokens, index) {
  let cursor = nextNonComment(tokens, index);
  let depth = 0;
  let typeHint = null;
  while (cursor < tokens.length) {
    if (tokens.kind(cursor) === COMMENT) { cursor += 1; continue; }
    if (depth === 0) {
      if (tokens.kind(cursor) === OP && ',=;)'.includes(tokens.value[cursor])) break;
      if (tokens.kind(cursor) === KW && !['nil', 'true', 'false', 'function'].includes(tokens.value[cursor])) break;
    }
    if (tokens.kind(cursor) === OP) {
      if ('([{<'.includes(tokens.value[cursor])) depth += 1;
      else if (')]}>' .includes(tokens.value[cursor])) { if (depth > 0) depth -= 1; else break; }
    } else if (tokens.kind(cursor) === IDENT && depth === 0 && !typeHint && !['any', 'unknown', 'never', 'nil'].includes(tokens.value[cursor].toLowerCase())) typeHint = normalizeClassName(tokens.value[cursor]);
    cursor += 1;
  }
  return [typeHint, cursor];
}

function collectAssignments(tokens, code) {
  const assignments = new Map();
  let index = 0;
  while (index < tokens.length - 1) {
    if (tokens.value[index] === 'local') {
      let cursor = nextNonComment(tokens, index);
      while (cursor < tokens.length) {
        if (tokens.kind(cursor) !== IDENT) break;
        cursor = nextNonComment(tokens, cursor);
        if (cursor < tokens.length && tokens.value[cursor] === ':') [, cursor] = skipTypeAnnotation(tokens, cursor);
        if (cursor < tokens.length && tokens.value[cursor] === ',') { cursor = nextNonComment(tokens, cursor); continue; }
        break;
      }
      index = cursor + 1;
      continue;
    }
    if (!tokens.reference(index)) { index += 1; continue; }
    const next = nextNonComment(tokens, index);
    if (next >= tokens.length || tokens.value[next] !== '=') { index += 1; continue; }
    const nextNext = nextNonComment(tokens, next);
    if (nextNext < tokens.length && tokens.value[nextNext] === '=') { index = nextNext + 1; continue; }
    const previous = prevNonComment(tokens, index);
    if (previous >= 0) {
      if (tokens.kind(previous) === KW && ['for', 'local'].includes(tokens.value[previous])) { index += 1; continue; }
      if (tokens.kind(previous) === OP && '~<>'.includes(tokens.value[previous])) { index += 1; continue; }
    }
    if (!assignments.has(tokens.value[index])) assignments.set(tokens.value[index], []);
    assignments.get(tokens.value[index]).push([index, next + 1, statementEnd(tokens, code, next)]);
    index = next + 1;
  }
  return assignments;
}

// Assignments and reservations are appended in token order.
function upperBound(ranges, declaration) {
  let low = 0, high = ranges.length;
  while (low < high) {
    const mid = (low + high) >>> 1;
    if (ranges[mid][0] <= declaration) low = mid + 1;
    else high = mid;
  }
  return low;
}

function inferMultiReturn(rhs, index) {
  const value = stripComments(rhs).trim();
  if (/^(?:pcall|xpcall)\s*\(/.test(value)) {
    if (index === 1) {
      const returned = /\breturn\s+(.+?)\s+end\s*[,)]/s.exec(value);
      if (returned) { const candidate = inferName(returned[1]); if (candidate) return candidate; }
      return 'Result';
    }
    return `Result${index}`;
  }
  if (/:\s*GetBoundingBox\s*\(\s*\)$/.test(value) && index === 1) return 'Size';
  if (/^string\s*\.\s*find\s*\(/.test(value)) {
    if (index === 1) return 'EndIndex';
    if (index >= 2) return 'Capture';
  }
  if (/^Color3\s*\.\s*toHSV\s*\(/.test(value)) {
    if (index === 1) return 'Saturation';
    if (index === 2) return 'Value';
  }
  return inferName(value);
}

const playerMembers = new Set('Character UserId DisplayName AccountAge Team TeamColor PlayerGui Backpack PlayerScripts StarterGear GetMouse Kick GetRankInGroup GetRoleInGroup IsInGroup IsFriendsWith LoadCharacter'.split(/\s+/));
const humanoidMembers = new Set('Health MaxHealth WalkSpeed JumpPower JumpHeight HipHeight TakeDamage ChangeState GetState LoadAnimation EquipTool UnequipTools'.split(/\s+/));
const inputMembers = new Set('KeyCode UserInputType UserInputState Delta'.split(/\s+/));
const partMembers = new Set('CFrame Anchored CanCollide Transparency BrickColor Material AssemblyLinearVelocity AssemblyAngularVelocity ApplyImpulse'.split(/\s+/));
const instanceMembers = new Set('Parent ClassName GetChildren GetDescendants FindFirstChild WaitForChild Destroy Clone GetAttribute SetAttribute'.split(/\s+/));

function usageHint(tokens, index) {
  const next = nextNonComment(tokens, index);
  if (next >= tokens.length || tokens.kind(next) !== OP || !'.:'.includes(tokens.value[next])) {
    if (next < tokens.length && tokens.value[next] === '(') return 'Callback';
    if (next < tokens.length && tokens.kind(next) === OP && '+-*/%^'.includes(tokens.value[next])) return 'Num';
    return null;
  }
  const memberIndex = nextNonComment(tokens, next);
  if (memberIndex >= tokens.length || tokens.kind(memberIndex) !== IDENT) return null;
  const member = tokens.value[memberIndex];
  if (member === 'WaitForChild' || member === 'FindFirstChild') {
    const open = nextNonComment(tokens, memberIndex);
    if (open < tokens.length && tokens.value[open] === '(') {
      const arg = nextNonComment(tokens, open);
      if (arg < tokens.length && tokens.kind(arg) === STRING) {
        const value = tokens.value[arg].replace(/^["'`]|["'`]$/g, '');
        if (['Humanoid', 'HumanoidRootPart', 'Head', 'Torso', 'UpperTorso'].includes(value)) return 'Character';
        if (['PlayerGui', 'Backpack', 'PlayerScripts', 'StarterGear'].includes(value)) return 'Player';
      }
    }
  }
  if (member === 'IsA') {
    const open = nextNonComment(tokens, memberIndex);
    if (open < tokens.length && tokens.value[open] === '(') {
      const arg = nextNonComment(tokens, open);
      if (arg < tokens.length && tokens.kind(arg) === STRING) {
        const name = safeIdent(normalizeClassName(tokens.value[arg].replace(/^["'`]|["'`]$/g, '')));
        if (name) return name;
      }
    }
  }
  if (playerMembers.has(member)) return 'Player';
  if (humanoidMembers.has(member)) return 'Humanoid';
  if (inputMembers.has(member)) return 'Input';
  if (partMembers.has(member)) return 'Part';
  if (instanceMembers.has(member)) return 'Inst';
  return null;
}

// Check all untyped parameters together. An unused parameter should not
// cause another complete scan of a long function body.
function inferParameters(tokens, params, hints, start, end) {
  const pending = new Map();
  for (let i = 0; i < params.length; i++) {
    const param = params[i];
    const name = param[1];
    if (!isPlaceholder(name)) continue;
    param[2] = hints?.[i] || safeIdent(param[2]);
    if (!param[2]) pending.set(name, null);
  }
  let missing = pending.size;
  for (let i = start; missing && i < end; i++) {
    const value = tokens.value[i];
    if (!tokens.reference(i) || pending.get(value) !== null) continue;
    const hint = usageHint(tokens, i);
    if (hint) { pending.set(value, hint); missing--; }
  }
  return pending;
}

// Emit in token order. An inner local is renamed at its declaration but its
// initializer can still see an outer local with the same original name.
function applyRenames(code, tokens, byOld, rulesAt) {
  const output = [];
  let last = 0;
  for (let i = 0; i < tokens.length; i++) {
    if (!tokens.reference(i)) continue;
    const rules = byOld.get(tokens.value[i]);
    if (!rules) continue;
    let rule = rules.visible;
    while (rule && rule.end <= i) rule = rule.outer;
    if (rulesAt[i]) {
      rulesAt[i].outer = rule;
      rule = rulesAt[i];
    }
    rules.visible = rule;
    while (rule && rule.declaration !== i && (rule.active > i || rule.end <= i)) rule = rule.outer;
    if (!rule || rule.newName === tokens.value[i]) continue;
    output.push(code.slice(last, tokens.start(i)), rule.newName);
    last = tokens.end(i);
  }
  if (!last) return code;
  output.push(code.slice(last));
  return output.join('');
}

const singularNames = new Set(Object.values(singularmap));

function renameCode(code) {
  // Without declarations, only writes to generated names can produce rules.
  if (!/\b(?:local|function|for)\b/.test(code) && (!code.includes('=') || !/[A-Za-z_]\d/.test(code))) return code;
  const tokens = new Tokens(code);
  const count = tokens.length;
  if (!count) return code;
  const { scopeAt, actions } = indexScopes(tokens, code);
  const assignments = collectAssignments(tokens, code);
  const declared = new Map();
  const reserve = (name, index, end) => {
    if (isPlaceholder(name)) return;
    let ranges = declared.get(name);
    if (!ranges) declared.set(name, ranges = []);
    ranges.push([index, Math.max(end, ranges.at(-1)?.[1] ?? 0)]);
  };
  for (const index of actions) {
    if (tokens.value[index] !== 'local') continue;
    let cursor = nextNonComment(tokens, index);
    if (cursor < count && tokens.value[cursor] === 'function') {
      const fn = nextNonComment(tokens, cursor);
      if (fn < count && tokens.kind(fn) === IDENT) reserve(tokens.value[fn], fn, scopeAt[index].end);
    } else {
      while (cursor < count) {
        if (tokens.kind(cursor) !== IDENT) break;
        reserve(tokens.value[cursor], cursor, scopeAt[index].end);
        cursor = nextNonComment(tokens, cursor);
        if (cursor < count && tokens.value[cursor] === ':') [, cursor] = skipTypeAnnotation(tokens, cursor);
        if (cursor < count && tokens.value[cursor] === ',') { cursor = nextNonComment(tokens, cursor); continue; }
        break;
      }
    }
  }
  let changed = false;
  const byOld = new Map();
  const rulesAt = new Array(count);
  const addRename = (oldName, newName, declaration, active, end, global = false) => {
    if (oldName !== newName) changed = true;
    const scope = scopeAt[declaration];
    (scope.used ??= new Set()).add(newName);
    let rules = byOld.get(oldName);
    if (!rules) byOld.set(oldName, rules = []);
    const last = rules.at(-1);
    let outer = last;
    while (outer && outer.end <= declaration) outer = outer.outer;
    const latestEnd = Math.max(end, last?.latestEnd ?? 0);
    const rule = { newName, declaration, active, end, latestEnd, outer };
    // Global fallbacks are discovered last and may precede the first local.
    // Keep the local rules sorted for lookups at arbitrary assignment sites.
    if (global) rules.global = rule;
    else rules.push(rule);
    rulesAt[declaration] = rule;
  };
  const resolve = (word, at) => {
    const rules = byOld.get(word);
    if (!rules) return null;
    if (rules.global && at >= rules.global.active) return rules.global.newName;
    let rule = rules.at(-1);
    if (rule && rule.declaration > at) {
      let lo = 0, hi = rules.length;
      while (lo < hi) {
        const mid = (lo + hi) >>> 1;
        if (rules[mid].declaration <= at) lo = mid + 1;
        else hi = mid;
      }
      rule = rules[lo - 1];
    }
    // Skip expired sibling bindings even if their outer name is still visible.
    while (rule && (rule.active > at || rule.end <= at)) rule = rule.outer;
    return rule?.newName;
  };
  // Substitute only identifiers visible at the declaration. Do not rebuild the
  // expression character by character, or allocate an output if nothing changed.
  const expression = (from, to, at) => {
    if (from >= to) return '';
    let start = tokens.start(from);
    const end = tokens.rhsEnds?.get(to - 1) ?? tokens.end(to - 1);
    let text = '';
    if (byOld.size) {
      for (let i = from; i < to; i++) {
        if (!tokens.reference(i)) {
          if (tokens.kind(i) === NUM && tokens.value[i].includes('..')) {
            // Resolve adjacent concatenands for hints, not for token emission.
            const stop = Math.min(end, tokens.end(i));
            text += code.slice(start, tokens.start(i)) + code.slice(tokens.start(i), stop)
              .replace(/\.\.([A-Za-z_]\w*)/g, (_, id) => '..' + (resolve(id, at) ?? id));
            start = stop;
          }
          continue;
        }
        const name = resolve(tokens.value[i], at);
        if (!name || name === tokens.value[i]) continue;
        text += code.slice(start, tokens.start(i)) + name;
        start = tokens.end(i);
      }
    }
    return text + code.slice(start, end);
  };
  // Cache hints by their resolved expression, not the original spelling: v1
  // can refer to a different binding in every sibling scope. No cross-file state.
  const hints = new Map();
  const infer = text => {
    if (text.length > 256) return inferName(text);
    const hit = hints.get(text);
    if (hit !== undefined) return hit;
    const name = inferName(text);
    if (hints.size < 2048) hints.set(text, name);
    return name;
  };
  const usedAt = (index, name) => {
    for (let scope = scopeAt[index]; scope; scope = scope.parent) {
      if (index < scope.end && scope.used?.has(name)) return true;
    }
    return false;
  };
  const pickCandidate = (newName, oldName, nameIndex, scopeEnd, shadow) => {
    const taken = name => {
      if (usedAt(nameIndex, name) || keywords.has(name.toLowerCase())) return true;
      if (name === oldName) return shadow;
      const ranges = declared.get(name);
      if (!ranges) return false;
      // The last reservation starting before this scope ends holds the
      // maximum end of the entire prefix, including any outer declarations.
      const last = upperBound(ranges, scopeEnd - 1) - 1;
      return last >= 0 && ranges[last][1] > nameIndex;
    };
    let candidate = shadow || keywords.has(newName.toLowerCase()) ? joinSuffix(newName, 2) : newName;
    if (!taken(candidate)) return candidate;

    // Only skip suffixes already allocated in this scope. A conflicting
    // declaration in a nested scope may be out of range on the next query.
    const scope = scopeAt[nameIndex];
    const suffixes = scope.suffixes ??= new Map();
    let suffix = suffixes.get(newName) ?? 3;
    while (scope.used?.has(joinSuffix(newName, suffix))) suffix++;
    suffixes.set(newName, suffix);
    do candidate = joinSuffix(newName, suffix++); while (taken(candidate));
    return candidate;
  };
  for (const index of actions) {
    if (tokens.value[index] === 'local') {
      let cursor = nextNonComment(tokens, index);
      if (cursor < count && tokens.value[cursor] === 'function') {
        const functionToken = nextNonComment(tokens, cursor);
        if (functionToken < count && tokens.kind(functionToken) === IDENT) {
          const oldName = tokens.value[functionToken];
          const end = scopeAt[index].end;
          if (isPlaceholder(oldName)) addRename(oldName, pickCandidate('func', oldName, functionToken, end, false), functionToken, functionToken, end);
          else addRename(oldName, oldName, functionToken, functionToken, end);
        }
        continue;
      }
      const names = [];
      while (cursor < count) {
        if (tokens.kind(cursor) !== IDENT) break;
        const nameIndex = cursor;
        const oldName = tokens.value[cursor];
        let typeHint = null;
        cursor = nextNonComment(tokens, cursor);
        if (cursor < count && tokens.value[cursor] === ':') [typeHint, cursor] = skipTypeAnnotation(tokens, cursor);
        names.push([nameIndex, oldName, typeHint]);
        if (cursor < count && tokens.value[cursor] === ',') { cursor = nextNonComment(tokens, cursor); continue; }
        break;
      }
      if (!names.length) continue;
      const hasEquals = cursor < count && tokens.value[cursor] === '=';
      const commas = [];
      const end = hasEquals ? statementEnd(tokens, code, cursor, commas) : cursor;
      let afterRhs = end;
      for (let scan = cursor + 1; scan < end; scan++) {
        if (tokens.value[scan] === 'function') { afterRhs = scan; break; }
      }
      let shared;
      const scopeEnd = scopeAt[index].end;
      for (let nameIndex = 0; nameIndex < names.length; nameIndex += 1) {
        const [declaration, oldName, typeHint] = names[nameIndex];
        if (oldName === '_' || (oldName.startsWith('_') && !isPlaceholder(oldName))) continue;
        let rawName = null;
        let swappedRhs = null;
        if (hasEquals) {
          if (nameIndex <= commas.length) {
            const from = nameIndex === 0 ? cursor : commas[nameIndex - 1];
            swappedRhs = expression(from + 1, commas[nameIndex] ?? end, declaration);
            rawName = infer(swappedRhs);
            if (!commas.length) shared = swappedRhs;
          } else if (!commas.length) {
            swappedRhs = shared ??= expression(cursor + 1, end, declaration);
            rawName = inferMultiReturn(swappedRhs, nameIndex);
          }
        }
        if (!rawName && typeHint) rawName = safeIdent(typeHint);
        const writes = assignments.get(oldName);
        const first = writes ? upperBound(writes, declaration) : 0;
        if (!rawName && writes) {
          for (let i = first; i < writes.length && writes[i][0] < scopeEnd; i++) {
            const [assignmentIndex, from, to] = writes[i];
            const swapped = expression(from, to, assignmentIndex);
            const candidate = infer(swapped);
            if (candidate) { rawName = candidate; swappedRhs = swapped; break; }
          }
        }
        if (!rawName && swappedRhs !== null && /^\{.*\}$/s.test(stripComments(swappedRhs).trim()) && isPlaceholder(oldName)) rawName = 'Tbl';
        if (!rawName) {
          addRename(oldName, oldName, declaration, afterRhs, scopeEnd);
          continue;
        }
        const newName = camel(rawName);
        let shadow = false;
        const clean = swappedRhs && stripComments(swappedRhs).trim();
        if (clean && startsWithName(clean, newName)) {
          shadow = clean !== newName;
          if (!shadow && writes) {
            for (let i = first; i < writes.length && writes[i][0] < scopeEnd; i++) {
              const [, from, to] = writes[i];
              if (from >= to || stripComments(code.slice(tokens.start(from), tokens.end(to - 1))).trim() !== newName) {
                shadow = true;
                break;
              }
            }
          }
        }
        if (newName === oldName && !shadow && !usedAt(declaration, newName) && !keywords.has(newName.toLowerCase())) {
          addRename(oldName, oldName, declaration, afterRhs, scopeEnd);
          continue;
        }
        addRename(oldName, pickCandidate(newName, oldName, declaration, scopeEnd, shadow), declaration, afterRhs, scopeEnd);
      }
      continue;
    }
    if (tokens.value[index] === 'function') {
      const functionEnd = scopeAt[index].end;
      let open = nextNonComment(tokens, index);
      while (open < count && tokens.value[open] !== '(') open = nextNonComment(tokens, open);
      if (open < count) {
        let hints = null;
        const p1 = prevNonComment(tokens, index);
        if (p1 >= 0 && tokens.value[p1] === '(') {
          const p2 = prevNonComment(tokens, p1);
          if (p2 >= 0 && tokens.kind(p2) === IDENT && ['Connect', 'Once', 'ConnectParallel'].includes(tokens.value[p2])) {
            const p3 = prevNonComment(tokens, p2);
            if (p3 >= 0 && tokens.kind(p3) === OP && '.:'.includes(tokens.value[p3])) {
              const p4 = prevNonComment(tokens, p3);
              if (p4 >= 0 && tokens.kind(p4) === IDENT) {
                const signalName = resolve(tokens.value[p4], p4) || tokens.value[p4];
                const baseSignal = signalName.replace(/_?\d+$/, '').toLowerCase();
                hints = signalparams[baseSignal] || signalparams[tokens.value[p4].toLowerCase()] || null;
              }
            }
          }
        }
        const params = [];
        let cursor = nextNonComment(tokens, open);
        while (cursor < count) {
          if (tokens.value[cursor] === ')') { cursor += 1; break; }
          if (tokens.value[cursor] === '.') { cursor = nextNonComment(tokens, cursor); continue; }
          if (tokens.kind(cursor) === IDENT) {
            const parameter = cursor;
            const name = tokens.value[cursor];
            let typeHint = null;
            cursor = nextNonComment(tokens, cursor);
            if (cursor < count && tokens.value[cursor] === ':') [typeHint, cursor] = skipTypeAnnotation(tokens, cursor);
            params.push([parameter, name, typeHint]);
            if (cursor < count && tokens.value[cursor] === ',') cursor = nextNonComment(tokens, cursor); else continue;
          } else cursor += 1;
        }
        const usages = inferParameters(tokens, params, hints, cursor, functionEnd);
        for (const [parameter, name, hint] of params) {
          if (name === '_') continue;
          if (isPlaceholder(name)) {
            const raw = hint || usages.get(name) || 'Arg';
            addRename(name, pickCandidate(camel(raw), name, parameter, functionEnd, false), parameter, parameter, functionEnd);
          } else addRename(name, name, parameter, parameter, functionEnd);
        }
      }
      continue;
    }
    if (tokens.value[index] === 'for') {
      const loopEnd = scopeAt[index].end;
      const variables = [];
      let cursor = nextNonComment(tokens, index);
      while (cursor < count) {
        if (tokens.kind(cursor) !== IDENT) break;
        const declaration = cursor;
        const name = tokens.value[cursor];
        let typeHint = null;
        cursor = nextNonComment(tokens, cursor);
        if (cursor < count && tokens.value[cursor] === ':') [typeHint, cursor] = skipTypeAnnotation(tokens, cursor);
        variables.push([declaration, name, typeHint]);
        if (cursor < count && tokens.value[cursor] === ',') { cursor = nextNonComment(tokens, cursor); continue; }
        break;
      }
      if (variables.length && cursor < count) {
        let doIndex = cursor + 1;
        let depth = 0;
        while (doIndex < count) {
          if (tokens.kind(doIndex) === OP) { if ('([{'.includes(tokens.value[doIndex])) depth += 1; else if (')]}'.includes(tokens.value[doIndex]) && depth > 0) depth -= 1; }
          else if (tokens.value[doIndex] === 'do' && depth === 0) break;
          doIndex += 1;
        }
        if (tokens.value[cursor] === '=') {
          const [declaration, name] = variables[0];
          if (isPlaceholder(name)) addRename(name, pickCandidate('index', name, declaration, loopEnd, false), declaration, doIndex, loopEnd);
          else addRename(name, name, declaration, doIndex, loopEnd);
        } else if (tokens.value[cursor] === 'in') {
          const iterator = expression(cursor + 1, doIndex, cursor);
          const ipairs = /^ipairs\s*\(/.test(iterator);
          let collection = iterator;
          const iteratorMatch = /^(?:ipairs|pairs)\s*\((.+)\)$/s.exec(iterator);
          if (iteratorMatch) collection = iteratorMatch[1].trim();
          else { const nextMatch = /^next\s*,\s*(.+)$/s.exec(iterator); if (nextMatch) collection = nextMatch[1].trim(); }
          const inferred = infer(collection);
          let valueName = inferred ? singularizeIndexed(inferred) : 'Value';
          if (valueName === inferred && inferred) {
            const tagged = /GetTagged\s*\(\s*["']([^"']+)["']/.exec(collection);
            if (tagged) valueName = normalizeClassName(tagged[1]);
            else if (!singularNames.has(valueName)) valueName = 'Value';
          }
          for (let variableIndex = 0; variableIndex < variables.length; variableIndex += 1) {
            const [declaration, name, typeHint] = variables[variableIndex];
            if (name === '_') continue;
            if (isPlaceholder(name)) {
              const raw = typeHint && safeIdent(typeHint) ? safeIdent(typeHint) : variableIndex === 0 ? (ipairs ? 'Index' : 'Key') : variableIndex === 1 ? valueName : `Value${variableIndex}`;
              addRename(name, pickCandidate(camel(raw), name, declaration, loopEnd, false), declaration, doIndex, loopEnd);
            } else addRename(name, name, declaration, doIndex, loopEnd);
          }
        }
      }
      continue;
    }
  }
  for (const [oldName, list] of assignments) {
    if (!isPlaceholder(oldName)) continue;
    const rules = byOld.get(oldName) || [];
    // Both lists are in source order. Track the furthest end seen so far.
    let cursor = 0, coveredUntil = 0;
    for (const [assignmentIndex, from, to] of list) {
      while (cursor < rules.length && rules[cursor].declaration <= assignmentIndex) {
        coveredUntil = rules[cursor++].latestEnd;
      }
      if (assignmentIndex < coveredUntil) continue;
      const raw = infer(expression(from, to, assignmentIndex));
      if (!raw) continue;
      addRename(oldName, pickCandidate(camel(raw), oldName, assignmentIndex, count, false), assignmentIndex, assignmentIndex, count, true);
      break;
    }
  }
  return changed ? applyRenames(code, tokens, byOld, rulesAt) : code;
}

module.exports = { renameCode, tokenize, inferName };
