// Headless unit tests of the pure logic in ../index.html. Run: node test_page.js
const fs = require("fs"), vm = require("vm"), path = require("path"), assert = require("assert");
const html = fs.readFileSync(path.join(__dirname, "..", "index.html"), "utf8");
const src = html.match(/<script>([\s\S]*)<\/script>/)[1];
const ctx = {Math, JSON, encodeURIComponent}; ctx.globalThis = ctx;
vm.createContext(ctx); vm.runInContext(src, ctx);
const T = ctx.__nrTest;
const near = (a, b) => a.forEach((v, i) => assert(Math.abs(v - b[i]) < 1e-9, a + " != " + b));
// phone upright in landscape, gravity reads +g up (Android)
near(T.mapAccel(90, false, -9.8, 0, 0), [0, 9.8, 0]);    // device left edge up (rotated CCW)
near(T.mapAccel(270, false, 9.8, 0, 0), [0, 9.8, 0]);    // device right edge up (rotated CW)
near(T.mapAccel(90, false, 0, 0, 9.8), [0, 0, 9.8]);     // lying flat, screen up
near(T.mapAccel(90, true, 0, 0, -9.8), [0, 0, 9.8]);     // iOS sign flip
near(T.mapAccel(90, false, 0, 9.8, 0), [9.8, 0, 0]);     // device top = screen right when rotated CCW
near(T.mapAccel(270, false, 0, 9.8, 0), [-9.8, 0, 0]);
near(T.mapGyro(90, 1, 2, 3), [3, -2, 1]);
// D-pad
const L = 1 << T.BTN.left, R = 1 << T.BTN.right, U = 1 << T.BTN.up, D = 1 << T.BTN.down;
assert.strictEqual(T.dpadBits(0, 0, 100), 0);
assert.strictEqual(T.dpadBits(-80, 0, 100), L);
assert.strictEqual(T.dpadBits(80, 5, 100), R);
assert.strictEqual(T.dpadBits(0, -80, 100), U);
assert.strictEqual(T.dpadBits(3, 80, 100), D);
assert.strictEqual(T.dpadBits(-60, -60, 100), L | U);
assert.strictEqual(T.dpadBits(60, 60, 100), R | D);
assert.strictEqual(T.dpadBits(300, 0, 100), 0);
// shake
const sh = T.makeShake(); let fired = 0;
for (let i = 0; i < 20; i++) fired += sh(i * 16, [0, 9.8, 0]);
assert.strictEqual(fired, 0);
assert.strictEqual(sh(400, [30, -10, 15]), true);
assert.strictEqual(sh(416, [-30, 20, 0]), false);  // rate limited
// state / url
const s = JSON.parse(T.buildState(5, 0x41, [1.234, 2, 3], [0, 0, 0.005]));
assert.deepStrictEqual(s, {type: "state", seq: 5, buttons: 65, accel: [1.23, 2, 3], gyro: [0, 0, 0.01]});
assert.strictEqual(T.wsUrl("https:", "1.2.3.4:8790", "ab", ""), "wss://1.2.3.4:8790/ws?t=ab");
assert.strictEqual(T.wsUrl("http:", "h:1", "", "s1"), "ws://h:1/ws?s=s1");
console.log("page logic tests passed");
