// node check_test_groups.mjs <group>.files...
//
// Finds names that two test files of one executable define differently (build_files/test_group.cmake). The linker reports
// functions that clash, but of inline functions, templates and the methods of structs it keeps one without a word,
// and the other file's test then runs code that isn't its own. So such a name has to be in an unnamed namespace, or
// be static. This reads the source text: definitions at namespace scope, outside every unnamed namespace,
// in the test files and in the headers of the tests that they include.
import {existsSync, readFileSync} from 'node:fs'
import {basename, dirname, resolve, sep} from 'node:path'

// Blanks out comments, strings and preprocessor lines, and keeps the line breaks.
function strip(text) {
  const blank = (s) => s.replace(/[^\n]/g, ' ')
  return text
    .replace(
      /\/\*[\s\S]*?\*\/|\/\/[^\n]*|\bR"([^(\n]*)\([\s\S]*?\)\1"|"(?:\\.|[^"\\\n])*"|(?<![0-9a-fA-F])'(?:\\.|[^'\\\n])+'/g,
      (s) => (s[0] === '/' ? blank(s) : '""' + blank(s.slice(2)))
    )
    .replace(/^[ \t]*#(?:[^\n\\]|\\[\s\S])*/gm, blank)
}

// The names that a file defines at namespace scope with a linkage that other files could share: [name, line].
export function definitions(source) {
  const text = strip(source)
  const found = []
  const hidden = new Set() // types in unnamed namespaces: a template specialized for one is this file's own
  const scopes = [] // each open brace: {kind: 'namespace' | 'hidden' | 'body', name}
  let head = ''
  let line = 1
  let headLine = 1
  const path = () => scopes.map((s) => s.name).filter(Boolean)
  const open = () => scopes.every((s) => s.kind === 'namespace')
  const add = (name) => found.push([[...path(), name].join('::'), headLine])
  for (const c of text) {
    if (c === '\n') line++
    if (c === '{') {
      const h = head.trim().replace(/\s+/g, ' ')
      let m
      if ((m = /^(?:inline )?namespace\b ?([\w:]*)$/.exec(h))) {
        scopes.push({kind: m[1] ? 'namespace' : 'hidden', name: m[1]})
      } else if (/^extern ""$/.test(h)) {
        scopes.push({kind: 'namespace', name: ''})
      } else {
        const type = /^(?:template ?<.*> ?)?(?:struct|class|union|enum(?: class| struct)?)\b(?: alignas ?\((?:[^()]|\((?:[^()]|\([^()]*\))*\))*\))? ([\w:]+(?: ?<[^{]*>)?)/.exec(h)
        if (type && !open()) hidden.add(type[1])
        if (open()) {
          const shared = /^(?:template\b|.*\b(?:inline|consteval)\b)|^(?:\w+ )*constexpr\b.*\(/.test(h) && !/\bstatic\b/.test(h)
          if (type && !/^[^:]*\) ?(?:const)?$/.test(h.slice(type[0].length))) add(type[1])
          else if (shared) add(h.replace(/^template ?<.*?> /, '').replace(/ ?(?:const|noexcept|override)?$/, ''))
        }
        scopes.push({kind: 'body', name: ''})
      }
      head = ''
    } else if (c === '}') {
      scopes.pop()
      head = ''
    } else if (c === ';') {
      head = ''
    } else {
      if (!head) headLine = line
      if (head || c.trim()) head += c
    }
  }
  return found.filter(([name]) => !(/<(.*)>$/.exec(name)?.[1].match(/\w+/g) ?? []).some((word) => hidden.has(word)))
}

// What a file defines, and the headers of the tests (in a folder named `tests`) that it includes by a quoted path: one
// relative to the file, to a folder above it, or to the `tests` folder.
const kept = new Map()
function read(file) {
  let r = kept.get(file)
  if (!r) {
    const text = readFileSync(file, 'utf8')
    r = {names: definitions(text), includes: []}
    kept.set(file, r)
    for (const [, name] of text.matchAll(/^[ \t]*#[ \t]*include[ \t]+"([^"\n]+)"/gm)) {
      let dir = dirname(file)
      while (dir.split(sep).includes('tests') && !existsSync(resolve(dir, name))) dir = dirname(dir)
      const header = resolve(dir, name)
      if (dirname(header).split(sep).includes('tests') && existsSync(header)) r.includes.push(header)
    }
  }
  return r
}

// Adds a file and all that it includes.
function collect(file, found) {
  if (!found.has(file)) {
    found.add(file)
    for (const header of read(file).includes) collect(header, found)
  }
}

let clashes = 0
let files = 0
for (const list of process.argv.slice(2)) {
  const group = basename(list, '.files')
  const seen = new Map()
  const parts = new Set()
  // (CMake writes the lists with CR LF on Windows)
  for (const file of readFileSync(list, 'utf8').split(/\r?\n/).filter((f) => f.endsWith('.cc'))) {
    files++
    collect(resolve(file), parts)
  }
  for (const part of parts) {
    for (const [name, line] of read(part).names) {
      const first = seen.get(name)
      if (first && first.file !== part) {
        clashes++
        console.log(`${part}:${line}: ${name} is also defined in ${first.file}:${first.line} (${group})`)
      } else if (!first) {
        seen.set(name, {file: part, line})
      }
    }
  }
}
if (!files) {
  console.log('no test files to check')
}
console.log(`${files} files, ${clashes} names defined twice in one executable`)
process.exit(clashes || !files ? 1 : 0)
