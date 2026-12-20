#!/usr/bin/env node
'use strict';

const fs = require('fs');
const path = require('path');
const readline = require('readline');

function mapOutsideStrings(line, transformFn) {
  let out = '';
  let i = 0;
  while (i < line.length) {
    const ch = line[i];
    if (ch === '"' || ch === "'") {
      const quote = ch;
      let j = i + 1;
      while (j < line.length && line[j] !== quote) {
        if (line[j] === '\\') j++;
        j++;
      }
      const rawStr = line.slice(i, j + 1);
      if (quote === '"' && rawStr.includes('{') && rawStr.includes('}')) {
        const inner = rawStr.slice(1, -1).replace(/\{([^}]+)\}/g, (_, expr) => {
          return '${' + translateExpr(expr.trim()) + '}';
        });
        out += '`' + inner + '`';
      } else {
        out += rawStr;
      }
      i = j + 1;
    } else {
      let j = i;
      while (j < line.length && line[j] !== '"' && line[j] !== "'") j++;
      out += transformFn(line.slice(i, j));
      i = j;
    }
  }
  return out;
}

function translateExpr(expr) {
  if (!expr) return '';
  return mapOutsideStrings(expr, (seg) => {
    let s = seg;
    s = s.replace(/\bask\s+number\s+/g, '__say.askNum(');
    s = s.replace(/\bask\s+/g, '__say.ask(');
    s = s.replace(/\bfirst of\s+([A-Za-z_]\w*)/g, '$1[0]');
    s = s.replace(/\blast of\s+([A-Za-z_]\w*)/g, '$1[$1.length - 1]');
    s = s.replace(/\blength of\s+([A-Za-z_]\w*)/g, '$1.length');
    s = s.replace(/\bmy\./g, 'this.');
    s = s.replace(/\bis greater than\b/g, '>');
    s = s.replace(/\bis less than\b/g, '<');
    s = s.replace(/\bis at least\b/g, '>=');
    s = s.replace(/\bis at most\b/g, '<=');
    s = s.replace(/\bis not\b/g, '!==');
    s = s.replace(/\bequals\b/g, '===');
    s = s.replace(/\bis nothing\b/g, '=== null');
    s = s.replace(/\bis empty\b/g, '.length === 0');
    s = s.replace(/\bmod\b/g, '%');
    s = s.replace(/\band\b/g, '&&');
    s = s.replace(/\bor\b/g, '||');
    s = s.replace(/\bnot\s+/g, '!');
    s = s.replace(/\byes\b/g, 'true');
    s = s.replace(/\bno\b/g, 'false');
    s = s.replace(/\bnothing\b/g, 'null');
    return s;
  }).replace(/(__say\.ask(?:Num)?\()(`[^`]*`|"[^"]*"|'[^']*')/g, '$1$2)');
}

function stripInlineComment(line) {
  let inStr = null;
  for (let i = 0; i < line.length; i++) {
    const ch = line[i];
    if (inStr) {
      if (ch === '\\') { i++; continue; }
      if (ch === inStr) inStr = null;
    } else {
      if (ch === '"' || ch === "'") inStr = ch;
      else if (ch === '#') return line.slice(0, i);
    }
  }
  return line;
}

function cleanParams(rawParams) {
  if (!rawParams.trim()) return '';
  return rawParams.split(',').map(p => {
    const parts = p.split('=');
    const namePart = parts[0].split(':')[0].trim();
    if (parts.length > 1) return `${namePart} = ${translateExpr(parts.slice(1).join('=').trim())}`;
    return namePart;
  }).join(', ');
}

function compileSay(source) {
  const rawLines = source.replace(/\r\n/g, '\n').split('\n');
  const jsLines = [];
  const stack = [{ indent: -1, kind: 'root', vars: new Set(), constants: new Set() }];
  let inBlueprint = null;
  let blueprintFields = [];
  let blueprintMethods = [];

  function closeBlocksTo(indent) {
    while (stack.length > 1 && stack[stack.length - 1].indent >= indent) {
      const popped = stack.pop();
      if (popped.kind === 'blueprint') {
        const ctorArgs = blueprintFields.map(f => f.def ? `${f.name} = ${f.def}` : f.name).join(', ');
        jsLines.push(`class ${popped.name} {`);
        jsLines.push(`  constructor(${ctorArgs}) {`);
        blueprintFields.forEach(f => jsLines.push(`    this.${f.name} = ${f.name};`));
        jsLines.push(`  }`);
        blueprintMethods.forEach(m => jsLines.push(m));
        jsLines.push(`}`);
        inBlueprint = null;
        blueprintFields = [];
        blueprintMethods = [];
      } else if (popped.kind === 'route') {
        jsLines.push(`});`);
      } else if (inBlueprint) {
        blueprintMethods.push(`${'  '.repeat(Math.max(0, stack.length - 1))}}`);
      } else {
        jsLines.push(`${'  '.repeat(Math.max(0, stack.length - 1))}}`);
      }
    }
  }

  const currentScope = () => stack[stack.length - 1];
  const hasVar = (name) => stack.some(s => s.vars.has(name));
  const isConstant = (name) => stack.some(s => s.constants.has(name));
  const emit = (line) => {
    if (inBlueprint && currentScope().kind !== 'blueprint') blueprintMethods.push(line);
    else jsLines.push(line);
  };

  for (let i = 0; i < rawLines.length; i++) {
    const lineNo = i + 1;
    const original = rawLines[i];
    const noComment = stripInlineComment(original);
    const trimmed = noComment.trim();
    if (!trimmed) continue;

    if (original.includes('\t')) {
      throw { line: lineNo, message: 'Tabs were found at the start of this line.', hint: 'Use 4 spaces for indentation.' };
    }

    const prevLine = (jsLines[jsLines.length - 1] || '').trimEnd();
    const openBracketLine = prevLine.endsWith('[') || prevLine.endsWith('{') || prevLine.endsWith(',');
    if (openBracketLine && (trimmed === ']' || trimmed === '],' || trimmed === '}' || trimmed === '},' || trimmed.startsWith('{') || /^[A-Za-z_]\w*\s*:/.test(trimmed))) {
      const lit = translateExpr(trimmed);
      if (trimmed.startsWith(']') || trimmed.startsWith('}')) {
        emit(`${'  '.repeat(Math.max(0, stack.length - 1))}${lit}${trimmed.endsWith(',') ? '' : ';'}`);
      } else {
        emit(`${'  '.repeat(Math.max(0, stack.length - 1))}  ${lit}`);
      }
      continue;
    }

    const leadingSpaces = noComment.match(/^ */)[0].length;
    if (leadingSpaces <= currentScope().indent) closeBlocksTo(leadingSpaces);
    const pad = '  '.repeat(Math.max(0, stack.length - 1));

    if (inBlueprint && currentScope().kind === 'blueprint') {
      const fm = trimmed.match(/^([A-Za-z_]\w*)\s*:\s*([A-Za-z_]\w*)(?:\s*=\s*(.+))?$/);
      if (fm) {
        blueprintFields.push({ name: fm[1], type: fm[2], def: fm[3] ? translateExpr(fm[3].trim()) : null });
        continue;
      }
    }

    const bpMatch = trimmed.match(/^define blueprint\s+([A-Za-z_]\w*):$/);
    if (bpMatch) {
      inBlueprint = bpMatch[1];
      blueprintFields = [];
      blueprintMethods = [];
      stack.push({ indent: leadingSpaces, kind: 'blueprint', name: bpMatch[1], vars: new Set(), constants: new Set() });
      continue;
    }

    const taskMatch = trimmed.match(/^define task\s+([A-Za-z_]\w*)\s*\(([^)]*)\)(?:\s*->\s*[^:]+)?\s*:$/);
    if (taskMatch) {
      const fnName = taskMatch[1];
      const params = cleanParams(taskMatch[2]);
      const paramNames = taskMatch[2].split(',').map(p => p.split('=')[0].split(':')[0].trim()).filter(Boolean);
      if (inBlueprint) {
        blueprintMethods.push(`  ${fnName}(${params}) {`);
        stack.push({ indent: leadingSpaces, kind: 'method', vars: new Set(paramNames), constants: new Set() });
      } else {
        emit(`${pad}function ${fnName}(${params}) {`);
        stack.push({ indent: leadingSpaces, kind: 'function', vars: new Set(paramNames), constants: new Set() });
      }
      continue;
    }

    const keepMatch = trimmed.match(/^keep\s+([A-Za-z_]\w*)(?:\s+to\s+|\s*=(?!=)\s*)(.+)$/);
    if (keepMatch) {
      const [, name, val] = keepMatch;
      currentScope().vars.add(name);
      currentScope().constants.add(name);
      const expr = translateExpr(val.trim());
      emit(`${pad}const ${name} = ${expr}${(expr.endsWith('[') || expr.endsWith('{')) ? '' : ';'}`);
      continue;
    }

    const setMatch = trimmed.match(/^set\s+(my\.[A-Za-z_]\w*|[A-Za-z_]\w*(?:\.[A-Za-z_]\w*)?)(?:\s+to\s+|\s*=(?!=)\s*)(.+)$/);
    if (setMatch) {
      const [, target, val] = setMatch;
      const expr = translateExpr(val.trim());
      const semi = (expr.endsWith('[') || expr.endsWith('{')) ? '' : ';';
      if (target.startsWith('my.')) emit(`${pad}this.${target.slice(3)} = ${expr}${semi}`);
      else if (target.includes('.')) emit(`${pad}${target} = ${expr}${semi}`);
      else if (isConstant(target)) {
        throw { line: lineNo, message: `You tried to change "${target}", but it was locked with "keep".`, hint: `Use "set ${target} to ..." instead of "keep".` };
      } else if (hasVar(target)) emit(`${pad}${target} = ${expr}${semi}`);
      else {
        currentScope().vars.add(target);
        emit(`${pad}let ${target} = ${expr}${semi}`);
      }
      continue;
    }

    const showMatch = trimmed.match(/^show\s+(.+)$/);
    if (showMatch) { emit(`${pad}__say.show(${translateExpr(showMatch[1].trim())});`); continue; }

    const checkEq = trimmed.match(/^check\s+(.+?)\s+equals\s+(.+)$/);
    if (checkEq) {
      const left = translateExpr(checkEq[1].trim());
      const right = translateExpr(checkEq[2].trim());
      const label = trimmed.replace(/^check\s+/, '').replace(/"/g, '\\"');
      emit(`${pad}__say.check("${label}", (${left}) === (${right}));`);
      continue;
    }
    const checkNull = trimmed.match(/^check\s+(.+?)\s+is nothing$/);
    if (checkNull) {
      const left = translateExpr(checkNull[1].trim());
      const label = trimmed.replace(/^check\s+/, '').replace(/"/g, '\\"');
      emit(`${pad}__say.check("${label}", (${left}) === null);`);
      continue;
    }

    const addMatch = trimmed.match(/^add\s+(.+?)\s+to\s+([A-Za-z_]\w*)$/);
    if (addMatch) { emit(`${pad}${addMatch[2]}.push(${translateExpr(addMatch[1].trim())});`); continue; }

    const rmMatch = trimmed.match(/^remove\s+(.+?)\s+from\s+([A-Za-z_]\w*)$/);
    if (rmMatch) { emit(`${pad}__say.remove(${rmMatch[2]}, ${translateExpr(rmMatch[1].trim())});`); continue; }

    const ifMatch = trimmed.match(/^if\s+(.+):$/);
    if (ifMatch && !trimmed.startsWith('if it fails')) {
      emit(`${pad}if (${translateExpr(ifMatch[1].trim())}) {`);
      stack.push({ indent: leadingSpaces, kind: 'if', vars: new Set(), constants: new Set() });
      continue;
    }
    const elifMatch = trimmed.match(/^otherwise if\s+(.+):$/);
    if (elifMatch) {
      emit(`${pad}else if (${translateExpr(elifMatch[1].trim())}) {`);
      stack.push({ indent: leadingSpaces, kind: 'elif', vars: new Set(), constants: new Set() });
      continue;
    }
    if (trimmed === 'otherwise:') {
      emit(`${pad}else {`);
      stack.push({ indent: leadingSpaces, kind: 'else', vars: new Set(), constants: new Set() });
      continue;
    }
    if (trimmed === 'try:') {
      emit(`${pad}try {`);
      stack.push({ indent: leadingSpaces, kind: 'try', vars: new Set(), constants: new Set() });
      continue;
    }
    const catchMatch = trimmed.match(/^if it fails as\s+([A-Za-z_]\w*):$/);
    if (catchMatch) {
      emit(`${pad}catch (__err) { const ${catchMatch[1]} = __err.message || String(__err);`);
      stack.push({ indent: leadingSpaces, kind: 'catch', vars: new Set([catchMatch[1]]), constants: new Set() });
      continue;
    }
    const repeatMatch = trimmed.match(/^repeat\s+(.+?)\s+times:$/);
    if (repeatMatch) {
      emit(`${pad}for (let __i = 0; __i < (${translateExpr(repeatMatch[1].trim())}); __i++) {`);
      stack.push({ indent: leadingSpaces, kind: 'for', vars: new Set(), constants: new Set() });
      continue;
    }
    const forEachMatch = trimmed.match(/^for each\s+([A-Za-z_]\w*)\s+in\s+(.+):$/);
    if (forEachMatch) {
      emit(`${pad}for (const ${forEachMatch[1]} of (${translateExpr(forEachMatch[2].trim())})) {`);
      stack.push({ indent: leadingSpaces, kind: 'for', vars: new Set([forEachMatch[1]]), constants: new Set() });
      continue;
    }
    const whileMatch = trimmed.match(/^while\s+(.+):$/);
    if (whileMatch) {
      emit(`${pad}while (${translateExpr(whileMatch[1].trim())}) {`);
      stack.push({ indent: leadingSpaces, kind: 'while', vars: new Set(), constants: new Set() });
      continue;
    }
    if (trimmed === 'stop') { emit(`${pad}break;`); continue; }
    if (trimmed === 'skip') { emit(`${pad}continue;`); continue; }

    const returnMatch = trimmed.match(/^give back\s+(.+)$/);
    if (returnMatch) { emit(`${pad}return ${translateExpr(returnMatch[1].trim())};`); continue; }

    emit(`${pad}${translateExpr(trimmed)};`);
  }

  closeBlocksTo(-1);
  return jsLines.join('\n').replace(/\}\n(\s*)(else if|else|catch)\b/g, '} $2');
}

function main() {
  const [, , cmd, fileArg] = process.argv;
  if (!cmd || !fileArg || !['run', 'build'].includes(cmd)) {
    console.log('Usage:\n  say run <file.say>\n  say build <file.say>');
    process.exit(1);
  }

  const fullPath = path.resolve(process.cwd(), fileArg);
  if (!fs.existsSync(fullPath)) {
    console.error(`Error Coach: Could not find "${fileArg}".`);
    process.exit(1);
  }

  const source = fs.readFileSync(fullPath, 'utf8');
  let js;
  try {
    js = compileSay(source);
  } catch (err) {
    console.error(`\nSay Error Coach (Line ${err.line}):`);
    console.error(`  ${err.message}`);
    if (err.hint) console.error(`  Hint: ${err.hint}`);
    process.exit(1);
  }

  if (cmd === 'build') {
    const outPath = fullPath.replace(/\.say$/i, '') + '.js';
    fs.writeFileSync(outPath, js + '\n', 'utf8');
    console.log(`Built ${path.basename(outPath)}`);
    return;
  }

  let passed = 0;
  let failed = 0;
  const __say = {
    show(val) {
      if (val === null || val === undefined) console.log('nothing');
      else if (val === true) console.log('yes');
      else if (val === false) console.log('no');
      else console.log(val);
    },
    ask(label) {
      process.stdout.write(`${label} `);
      const buf = Buffer.alloc(1024);
      const bytes = fs.readSync(0, buf, 0, 1024, null);
      return buf.toString('utf8', 0, bytes).trim();
    },
    askNum(label) {
      const num = Number(__say.ask(label));
      return Number.isNaN(num) ? 0 : num;
    },
    remove(arr, item) {
      if (!Array.isArray(arr)) return;
      const idx = arr.indexOf(item);
      if (idx !== -1) arr.splice(idx, 1);
    },
    check(label, ok) {
      if (ok) { passed++; console.log(`PASS  ${label}`); }
      else { failed++; console.error(`FAIL  ${label}`); }
    }
  };

  try {
    new Function('__say', js)(__say);
    if (passed + failed > 0) {
      console.log(`\nChecks: ${passed}/${passed + failed} passed`);
      if (failed > 0) process.exit(1);
    }
  } catch (err) {
    console.error(`\nSay Error Coach (Runtime): ${err.message}`);
    process.exit(1);
  }
}

main();
