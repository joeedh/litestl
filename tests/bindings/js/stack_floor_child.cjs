// Child process of stack_floor.test.mjs: loads the addon in a fresh process (so Node's own
// flags, such as --stack-size, apply) and prints one line of JSON.
//   node [flags] stack_floor_child.cjs <addon> floor
//   node [flags] stack_floor_child.cjs <addon> deep <bytes>
// "deep" recurses in JS until the native frame is <bytes> above the floor of the first
// install, then loads the addon again (process.dlopen), which installs a second host.
const file = process.argv[2]
const mode = process.argv[3]
const a = require(file)
const bounds = a.stackBounds()

if (mode === 'floor') {
  console.log(JSON.stringify({floor: a.stackFloor(), frame: a.frameAddress(), ...bounds}))
} else if (mode === 'deep') {
  const first = a.stackFloor()
  const dist = Number(process.argv[4])
  const dive = () => {
    if (a.frameAddress() - first > dist) return dive()
    const m = {exports: {}}
    process.dlopen(m, file)
    return {second: m.exports.stackFloor(), frame: a.frameAddress()}
  }
  const r = dive()
  console.log(JSON.stringify({first, ...r, ...bounds}))
}
