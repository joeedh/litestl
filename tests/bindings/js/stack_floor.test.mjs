// The N-API host's stack floor (binding/napi/napi_stack.h; documentation/binding.md,
// "Foreign dispatch"): how it is measured and what it guards. N-API only; run.mjs runs
// this with LSTL_FIXTURE set to the addon.
import assert from 'node:assert/strict'
import {spawnSync} from 'node:child_process'
import {createRequire} from 'node:module'
import {dirname, join} from 'node:path'
import {test} from 'node:test'
import {fileURLToPath} from 'node:url'
import {Worker} from 'node:worker_threads'

const here = dirname(fileURLToPath(import.meta.url))
const file = process.env.LSTL_FIXTURE
if (!file) {
  throw new Error('LSTL_FIXTURE is not set (run through run.mjs)')
}
const addon = createRequire(import.meta.url)(file)
const KB = 1024

/** V8's stack limit in bytes: --stack-size (in KB) when given, else its 984 KB default. */
const limitOf = (execArgv) => {
  const flag = execArgv.find((a) => a.startsWith('--stack-size='))
  return (flag ? Number(flag.slice('--stack-size='.length)) : 984) * KB
}

/** Runs the child script in a new Node and returns its JSON line. */
const child = (nodeFlags, ...args) => {
  const r = spawnSync(process.execPath, [...nodeFlags, join(here, 'stack_floor_child.cjs'), file, ...args], {
    encoding: 'utf8',
  })
  assert.equal(r.status, 0, `child ${nodeFlags} ${args} failed (status ${r.status}, signal ${r.signal}): ${r.stderr}`)
  return JSON.parse(r.stdout.trim().split('\n').pop())
}

const bounds = addon.stackBounds()
const floor = addon.stackFloor()

test('the floor is a real address inside the thread stack', () => {
  assert.ok(bounds, 'this platform can find the stack')
  assert.ok(floor > bounds.low && floor < addon.frameAddress(), 'between the stack end and here')
})

/** Whether `at` is V8's limit for a stack that tops out at `high`. A recent V8 anchors the
 * limit at the stack's top; an older one at its own first frame, a few KB further down. */
const nearLimit = (at, high, limit) => at - (high - limit) < KB && high - limit - at < 16 * KB

test('the floor is at the stack top minus V8 limit (Windows)', {skip: process.platform !== 'win32'}, () => {
  const limit = limitOf(process.execArgv)
  assert.ok(nearLimit(floor, bounds.high, limit), `floor is ${floor - (bounds.high - limit)} bytes from the limit`)
})

test('the floor follows --stack-size below the real stack', {skip: process.platform !== 'win32'}, () => {
  for (const kb of [300, 984, 2000]) {
    const r = child([`--stack-size=${kb}`], 'floor')
    assert.ok(nearLimit(r.floor, r.high, kb * KB), `--stack-size=${kb}: ${r.high - r.floor} below the top`)
  }
})

/* A limit about 1 MB past the real stack, whose size differs by platform and by ulimit. */
const realKb = bounds ? Math.ceil((bounds.high - bounds.low) / KB) : 0
const beyond = `--stack-size=${realKb + 1000}`
const beyondSkip = !bounds ? 'no stack bounds' : realKb > 64 * KB ? `a ${realKb} KB stack is too large to walk` : false

test('a limit beyond the real stack ends the measuring above the real end, and does not kill the process', {skip: beyondSkip}, () => {
  const r = child([beyond], 'floor')
  assert.ok(limitOf([beyond]) > r.high - r.low, 'the limit is past the real stack')
  assert.ok(r.floor > r.low + 32 * KB, 'stopped short of the real end')
  assert.ok(r.floor < r.low + 160 * KB, `and close to it: ${(r.floor - r.low) / KB} KB above`)
})

test('the measuring takes well under 5 ms and leaves no exception and the stack trace limit alone', () => {
  addon.measureFloor() /* once to warm */
  const runs = []
  for (let i = 0; i < 20; i++) {
    const t = process.hrtime.bigint()
    const f = addon.measureFloor()
    runs.push(Number(process.hrtime.bigint() - t) / 1e6)
    assert.ok(Math.abs(f - floor) < KB, 'repeats give the same floor')
  }
  runs.sort((x, y) => x - y)
  console.log(`# measuring: median ${runs[10].toFixed(3)} ms, max ${runs[19].toFixed(3)} ms`)
  assert.ok(runs[10] < 5, `median ${runs[10]} ms`)
  assert.equal(Error.stackTraceLimit, 10, 'Error.stackTraceLimit is restored')
})

test('a measuring from deep in the stack gives a floor or none, and does not crash', () => {
  /* At 200 KB the whole recursion fits, so it measures the limit. Closer in, V8 may throw
   * at the first call, and the script's outer catch records a floor just below this frame;
   * whether it compiles the script first depends on the V8 version. */
  for (const above of [200 * KB, 60 * KB, 30 * KB, 10 * KB]) {
    const r = child([], 'deep', String(above))
    if (r.second === 0) {
      assert.ok(above < 100 * KB, `${above}: no floor although the stack was ample`)
      continue
    }
    assert.ok(r.second > r.low, `${above}: inside the stack`)
    assert.ok(r.second <= r.frame, `${above}: no higher than the install's own frame`)
    assert.ok(r.second >= r.first - KB, `${above}: not below the limit`)
    if (above >= 100 * KB) {
      assert.ok(Math.abs(r.second - r.first) < KB, `${above}: measured the limit`)
    }
  }
})

/* The script is strict, and failures of Error.stackTraceLimit don't give a false floor. */
const withStackTraceLimit = (descriptor, body) => {
  const saved = Object.getOwnPropertyDescriptor(Error, 'stackTraceLimit')
  Object.defineProperty(Error, 'stackTraceLimit', {configurable: true, ...descriptor})
  try {
    return body()
  } finally {
    Object.defineProperty(Error, 'stackTraceLimit', saved)
  }
}
const floorOrNone = (f, what) =>
  assert.ok(f === 0 || Math.abs(f - floor) < KB, `${what}: floor ${f - floor} bytes from the real one`)

test('an accessor on Error.stackTraceLimit can not reach the native callbacks', () => {
  /* Sloppy code (this file is strict), whose `.caller` works on a sloppy caller. */
  const state = {leaked: 'not called'}
  const setter = new Function(
    'state',
    `return function setter(v) {
       try { state.leaked = setter.caller ? setter.caller.arguments : setter.caller } catch (e) { state.leaked = 'threw' }
     }`
  )(state)
  const f = withStackTraceLimit({get: () => 10, set: setter}, () => addon.measureFloor())
  const leaked = state.leaked
  assert.ok(leaked === 'threw' || leaked == null, `the setter reached ${String(leaked)}`)
  floorOrNone(f, 'a setter that spies')
})

test('a throwing or read-only Error.stackTraceLimit gives a correct floor or none', () => {
  const boom = () => {
    throw new Error('boom')
  }
  floorOrNone(withStackTraceLimit({get: boom, set() {}}, () => addon.measureFloor()), 'a throwing getter')
  floorOrNone(withStackTraceLimit({get: () => 10, set: boom}, () => addon.measureFloor()), 'a throwing setter')
  floorOrNone(withStackTraceLimit({value: 10, writable: false}, () => addon.measureFloor()), 'read-only')
  assert.equal(Error.stackTraceLimit, 10)
})

/* glibc's main thread: CI ran this first, so the bounds are wide. */
const glibc = process.platform === 'linux' && !!process.report?.getReport().header.glibcVersionRuntime
test('the floor is near the stack top minus V8 limit (Linux, glibc)', {skip: !glibc || !bounds}, () => {
  const limit = limitOf(process.execArgv)
  const d = floor - (bounds.high - limit)
  assert.ok(d >= -64 * KB && d <= 8 * KB, `floor is ${d} bytes from stack top minus the limit (${limit} bytes)`)
})

test('a worker thread gets a floor of its own', async () => {
  const code = `
    const {parentPort, workerData} = require('node:worker_threads')
    const a = require(workerData)
    parentPort.postMessage({floor: a.stackFloor(), frame: a.frameAddress(), ...a.stackBounds()})`
  const inWorker = (stackSizeMb) =>
    new Promise((resolve, reject) => {
      const w = new Worker(code, {eval: true, workerData: file, resourceLimits: {stackSizeMb}})
      w.once('message', resolve)
      w.once('error', reject)
    })
  const [big, small] = [await inWorker(4), await inWorker(2)]
  for (const w of [big, small]) {
    assert.ok(w.floor > w.low && w.floor < w.frame && w.frame <= w.high, 'inside the worker stack')
    assert.notEqual(w.floor, floor)
    assert.ok(w.high - w.floor < w.high - w.low, 'the worker has its own limit')
  }
  /* Node keeps back the same amount of each worker's stack, whatever that amount is, so
   * the two floors differ by the difference in stack size. */
  const [bigDepth, smallDepth] = [big.high - big.floor, small.high - small.floor]
  assert.ok(bigDepth < 4096 * KB && smallDepth < 2048 * KB, 'each floor is inside its stack size')
  assert.ok(Math.abs(bigDepth - smallDepth - 2048 * KB) < 16 * KB, `${bigDepth} and ${smallDepth}`)
  assert.equal(addon.stackFloor(), floor, 'the main thread keeps its own')
})

/* ---- the guards ---- */

const handleFor = (impl) => addon.foreignHandle(impl)

test('foreign::call below the floor fails cleanly, and the same call above it works', () => {
  const h = handleFor({scale: (x) => x * 2})
  try {
    assert.equal(addon.rawProbeScale(h, 1.25), 2.5, 'above the floor')
    /* A floor above this frame: every call is below it. */
    addon.setStackFloor(addon.frameAddress() + 64 * KB)
    assert.ok(Number.isNaN(addon.rawProbeScale(h, 1.25)), 'below the floor')
    assert.match(addon.rawProbeError(), /too little stack left to call into a script/)
    assert.match(addon.rawProbeError(), /scale/, 'names the method')
    assert.equal(addon.foreignCount() > 0, true, 'the handle is still there')
  } finally {
    addon.setStackFloor(floor)
  }
  assert.equal(addon.rawProbeScale(h, 2), 4, 'above the floor again')
  addon.rawProbeRelease(h)
})

test('a floor of null turns the guard off', () => {
  const h = handleFor({scale: (x) => x * 2})
  try {
    addon.setStackFloor(0)
    assert.equal(addon.stackFloor(), 0)
    assert.equal(addon.rawProbeScale(h, 3), 6)
  } finally {
    addon.setStackFloor(floor)
  }
  addon.rawProbeRelease(h)
})

test('release below the floor makes no call into JS and leaks nothing', () => {
  const proto = WeakMap.prototype
  const real = proto.delete
  let deletes = 0
  proto.delete = function (k) {
    deletes++
    return real.call(this, k)
  }
  try {
    const memBefore = addon.getMemSize()
    const countBefore = addon.foreignCount()
    const obj = {scale: (x) => x * 2}
    const h = handleFor(obj)
    const h2 = handleFor({scale: (x) => x * 3})
    assert.equal(addon.foreignCount(), countBefore + 2)

    addon.setStackFloor(addon.frameAddress() + 64 * KB)
    addon.rawProbeRelease(h)
    addon.setStackFloor(floor)
    assert.equal(deletes, 0, 'no WeakMap.delete ran below the floor')
    assert.equal(addon.foreignCount(), countBefore + 1, 'the native side was released')

    /* The WeakMap still maps obj to the dead handle h; a new registration must cope. */
    const again = handleFor(obj)
    assert.ok(again > h, 'a new handle, never the stale one')
    assert.equal(addon.rawProbeScale(again, 1), 2, 'and it works')
    addon.rawProbeScale(h, 1)
    assert.match(addon.rawProbeError(), /unknown foreign handle/, 'the stale handle is dead')

    addon.rawProbeRelease(again)
    assert.equal(deletes, 1, 'above the floor release still deletes')
    addon.rawProbeRelease(h2)
    assert.equal(addon.foreignCount(), countBefore)
    assert.equal(addon.getMemSize(), memBefore, 'no native memory left')
  } finally {
    proto.delete = real
    addon.setStackFloor(floor)
  }
})
