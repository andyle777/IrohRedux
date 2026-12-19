// Tests for decorators (0.7.0): the TC39 stage-3 proposal, parsed by
// IrohRedux's own Acorn plugin (src/decorators-plugin.js) and desugared
// into plain calls (src/decorators.js) because Node cannot execute `@`
// syntax at all.
"use strict";

const { test } = require("node:test");
const assert = require("node:assert/strict");
const Iroh = require("../dist/iroh-node.js");

test("decorator: class decorator receives kind and name", () => {
  let { result } = Iroh.trace(`
    let seen = [];
    function log(cls, ctx) { seen.push(ctx.kind + ":" + ctx.name); return cls; }
    @log class Foo {}
    seen;
  `);
  assert.deepEqual(result, ["class:Foo"]);
});

test("decorator: class decorator returning a replacement wins", () => {
  let { result } = Iroh.trace(`
    function repl(cls, ctx) { return class Bar { hi() { return "replaced"; } }; }
    @repl class Foo { hi() { return "orig"; } }
    new Foo().hi();
  `);
  assert.equal(result, "replaced");
});

test("decorator: method decorator replaces the method", () => {
  let { result } = Iroh.trace(`
    function upper(m, ctx) { return function() { return m.call(this).toUpperCase(); }; }
    class C { @upper greet() { return "hello"; } }
    new C().greet();
  `);
  assert.equal(result, "HELLO");
});

test("decorator: method decorator sees kind, name, static and private", () => {
  let { result } = Iroh.trace(`
    let seen = [];
    function log(m, ctx) { seen.push([ctx.kind, ctx.name, ctx.static, ctx.private]); return m; }
    class C {
      @log m() { return 1; }
      @log static s() { return 2; }
    }
    new C().m(); C.s(); seen;
  `);
  assert.deepEqual(result, [
    ["method", "m", false, false],
    ["method", "s", true, false],
  ]);
});

test("decorator: field decorator initializer transforms the value", () => {
  let { result } = Iroh.trace(`
    function dbl(init, ctx) { return function(v) { return v * 2; }; }
    class C { @dbl x = 21; }
    new C().x;
  `);
  assert.equal(result, 42);
});

test("decorator: static field decorator initializer runs at definition", () => {
  let { result } = Iroh.trace(`
    function dbl(init, ctx) { return function(v) { return v * 2; }; }
    class C { @dbl static x = 21; }
    C.x;
  `);
  assert.equal(result, 42);
});

test("decorator: field decorator returning undefined keeps the value", () => {
  let { result } = Iroh.trace(`
    function noop(init, ctx) { return undefined; }
    class C { @noop x = 5; }
    new C().x;
  `);
  assert.equal(result, 5);
});

test("decorator: factory call fires CALL events for factory and decorator", () => {
  let { events, result } = Iroh.trace(`
    let calls = 0;
    function factory(tag) { calls++; return function(m, ctx) { return m; }; }
    class C { @factory("a") m() { return 1; } }
    new C().m() + calls;
  `, { events: ["CALL"] });
  assert.equal(result, 2);
  let names = events
    .filter((e) => e.event === "FUNCTION_CALL")
    .map((e) => e.name);
  assert.ok(names.includes("factory"), "factory() call traced: " + names);
  assert.ok(names.includes("m"), "decorated method call traced: " + names);
});

test("decorator: expressions evaluate in written order, apply in reverse", () => {
  // Per the proposal, decorator EXPRESSIONS evaluate in written
  // order (a's factory runs before b's), but the decorators
  // themselves APPLY in reverse (b first, then a). Observing the
  // applications alone would show ["b", "a"] — that is correct
  // application order, not an evaluation-order bug. So the test
  // watches the factories for evaluation order and the
  // applications for application order, separately.
  let { result } = Iroh.trace(`
    let evalOrder = [];
    let applyOrder = [];
    function factory(tag) {
      evalOrder.push(tag);
      return function(v, ctx) { applyOrder.push(tag); return v; };
    }
    class C { @factory("a") @factory("b") m() { return 1; } }
    new C().m();
    [evalOrder, applyOrder];
  `);
  assert.deepEqual(result, [["a", "b"], ["b", "a"]]);
});

test("decorator: element decorators apply before class decorators", () => {
  let { result } = Iroh.trace(`
    let order = [];
    function a(v, ctx) { order.push("class:" + ctx.kind); return v; }
    function b(v, ctx) { order.push("method:" + ctx.kind); return v; }
    @a class C { @b m() { return 1; } }
    order;
  `);
  assert.deepEqual(result, ["method:method", "class:class"]);
});

test("decorator: class expression form", () => {
  let { result } = Iroh.trace(`
    function tag(cls, ctx) { cls.tagged = true; return cls; }
    const C = @tag class { };
    C.tagged;
  `);
  assert.equal(result, true);
});

test("decorator: addInitializer runs static at definition, instance at construction", () => {
  let { result } = Iroh.trace(`
    let inits = [];
    function reg(v, ctx) { ctx.addInitializer(function() { inits.push("static:" + ctx.name); }); return v; }
    function regI(v, ctx) { ctx.addInitializer(function() { inits.push("instance:" + this.constructor.name); }); return v; }
    class C { @reg static s() { return 1; } @regI m() { return 2; } }
    new C().m(); inits;
  `);
  assert.deepEqual(result, ["static:s", "instance:C"]);
});

test("decorator: private method decorator applies through the class body", () => {
  let { result } = Iroh.trace(`
    let seen = [];
    function log(m, ctx) { seen.push(ctx.kind + ":" + ctx.name + ":" + ctx.private); return m; }
    class C { @log #m() { return 1; } get() { return this.#m(); } }
    [new C().get(), seen];
  `);
  assert.deepEqual(result, [1, ["method:#m:true"]]);
});

test("decorator: private field decorator initializer transforms the value", () => {
  let { result } = Iroh.trace(`
    function dbl(init, ctx) { return function(v) { return v * 2; }; }
    class C { @dbl #x = 21; get() { return this.#x; } }
    new C().get();
  `);
  assert.equal(result, 42);
});

test("decorator: access object reads and writes the member", () => {
  let { result } = Iroh.trace(`
    let acc;
    function grab(m, ctx) { acc = ctx.access; return m; }
    class C { @grab x = 7; }
    let c = new C();
    [acc.has(c), acc.get(c), (acc.set(c, 8), acc.get(c))];
  `);
  assert.deepEqual(result, [true, 7, 8]);
});

test("decorator: @ on a function is a parse error, not a silent drop", () => {
  assert.throws(
    () => Iroh.trace("@dec function f() {}"),
    (e) => e instanceof SyntaxError && /must precede a class/.test(e.message)
  );
});

test("decorator: undecorated accessor field reads and writes", () => {
  let { result } = Iroh.trace(`
    class C { accessor x = 1; }
    let c = new C();
    let before = c.x;
    c.x = 5;
    [before, c.x];
  `);
  assert.deepEqual(result, [1, 5]);
});

test("decorator: undecorated accessor with a computed key evaluates the key once", () => {
  // The desugar builds a get/set pair; without the key temp the
  // computed key was cloned into both elements and ran twice.
  let { result } = Iroh.trace(`
    let calls = 0;
    function key() { calls++; return "x"; }
    class C { accessor [key()] = 1; }
    let c = new C();
    c.x = 7;
    [calls, c.x];
  `);
  assert.deepEqual(result, [1, 7]);
  // Static, same shape.
  let r2 = Iroh.trace(`
    let calls = 0;
    function key() { calls++; return "x"; }
    class C { static accessor [key()] = 3; }
    [calls, C.x];
  `);
  assert.deepEqual(r2.result, [1, 3]);
});

test("decorator: undecorated static accessor field reads and writes", () => {
  let { result } = Iroh.trace(`
    class C { static accessor y = 2; }
    let before = C.y;
    C.y = 9;
    [before, C.y];
  `);
  assert.deepEqual(result, [2, 9]);
});

test("decorator: accessor decorator sees kind accessor and may replace get/set", () => {
  let { result } = Iroh.trace(`
    let seen = [];
    function dec(v, ctx) {
      seen.push(ctx.kind + ":" + ctx.name);
      return { get: function() { return 100; }, set: function(v) {} };
    }
    class C { @dec accessor x = 1; }
    let c = new C();
    [c.x, seen];
  `);
  assert.deepEqual(result, [100, ["accessor:x"]]);
});

test("decorator: accessor decorator returning undefined keeps the value", () => {
  let { result } = Iroh.trace(`
    let seen = [];
    function dec(v, ctx) { seen.push(ctx.kind); }
    class C { @dec accessor x = 4; }
    [new C().x, seen];
  `);
  assert.deepEqual(result, [4, ["accessor"]]);
});

test("decorator: accessor decorator {init} transforms the initial value", () => {
  let { result } = Iroh.trace(`
    function dec(v, ctx) { return { init: function(x) { return x * 10; } }; }
    class C { @dec accessor x = 3; }
    new C().x;
  `);
  assert.equal(result, 30);
});

test("decorator: accessor {init} functions run innermost first", () => {
  let { result } = Iroh.trace(`
    function d1(v, ctx) { return { init: function(x) { return x + 100; } }; }
    function d2(v, ctx) { return { init: function(x) { return x * 2; } }; }
    class C { @d1 @d2 accessor x = 3; }
    new C().x;
  `);
  // d2 applies first, so its init runs first (3 * 2 = 6), then d1's (6 + 100).
  assert.equal(result, 106);
});

test("decorator: static accessor decorator {init} applies after the class", () => {
  let { result } = Iroh.trace(`
    function dec(v, ctx) { return { init: function(x) { return x + 1; } }; }
    class C { @dec static accessor y = 5; }
    C.y;
  `);
  assert.equal(result, 6);
});

test("decorator: accessor context access reads and writes", () => {
  let { result } = Iroh.trace(`
    let acc;
    function dec(v, ctx) { acc = ctx.access; return v; }
    class C { @dec accessor x = 1; }
    let c = new C();
    let before = acc.get(c);
    acc.set(c, 8);
    [before, c.x, acc.has(c)];
  `);
  assert.deepEqual(result, [1, 8, true]);
});

test("decorator: computed accessor key evaluates exactly once", () => {
  let { result } = Iroh.trace(`
    let keyCalls = 0;
    function key() { keyCalls++; return "m"; }
    function dec(v, ctx) { return v; }
    class C { @dec accessor [key()] = 13; }
    let c = new C();
    [c.m, keyCalls];
  `);
  assert.deepEqual(result, [13, 1]);
});

test("decorator: computed method key evaluates exactly once", () => {
  let { result } = Iroh.trace(`
    let keyCalls = 0;
    function key() { keyCalls++; return "m"; }
    function dec(fn) { return fn; }
    class C { @dec [key()]() { return 42; } }
    let c = new C();
    [c.m(), keyCalls];
  `);
  assert.deepEqual(result, [42, 1]);
});

test("decorator: decorator expressions evaluate in definition order across static and instance", () => {
  let { result } = Iroh.trace(`
    let order = [];
    function mk(name) { order.push("eval:" + name); return function(v, ctx) { order.push("apply:" + name); return v; }; }
    class C {
      @mk("inst") x = 1;
      @mk("stat") static y = 2;
    }
    order;
  `);
  assert.deepEqual(result, ["eval:inst", "eval:stat", "apply:inst", "apply:stat"]);
});

test("decorator: accessor is still a plain name when no name follows it", () => {
  let { result } = Iroh.trace(`
    class A { accessor() { return 7; } }
    class B { accessor = 3; }
    class C { accessor; }
    [new A().accessor(), new B().accessor, new C().accessor];
  `);
  assert.deepEqual(result, [7, 3, undefined]);
});

test("decorator: decorated private accessor is a clear error, not a silent drop", () => {
  assert.throws(
    () => Iroh.trace("function dec(v) { return v; } class C { @dec accessor #p = 1; }"),
    /private accessor/
  );
});

test("decorator: public getter decorator replaces the getter", () => {
  let { result } = Iroh.trace(`
    let seen = [];
    function dbl(g, ctx) { seen.push(ctx.kind + ":" + ctx.name); return function() { return g.call(this) * 2; }; }
    class C { @dbl get x() { return 21; } }
    [new C().x, seen];
  `);
  assert.deepEqual(result, [42, ["getter:x"]]);
});

test("decorator: public setter decorator replaces the setter", () => {
  let { result } = Iroh.trace(`
    let seen = [];
    function rec(s, ctx) { seen.push(ctx.kind + ":" + ctx.name); return function(v) { this._v = v * 2; }; }
    class C { @rec set x(v) { this._v = v; } get x() { return this._v; } }
    let c = new C(); c.x = 21; [c.x, seen];
  `);
  assert.deepEqual(result, [42, ["setter:x"]]);
});

test("decorator: private getter decorator applies through the class body", () => {
  let { result } = Iroh.trace(`
    let seen = [];
    function dbl(g, ctx) { seen.push(ctx.kind + ":" + ctx.name + ":" + ctx.private); return function() { return g.call(this) * 2; }; }
    class C { @dbl get #x() { return 21; } get() { return this.#x; } }
    [new C().get(), seen];
  `);
  assert.deepEqual(result, [42, ["getter:#x:true"]]);
});

test("decorator: private setter decorator applies through the class body", () => {
  let { result } = Iroh.trace(`
    let seen = [];
    function rec(s, ctx) { seen.push(ctx.kind + ":" + ctx.name + ":" + ctx.private); return function(v) { this._v = v * 2; }; }
    class C { @rec set #x(v) { this._v = v; } set(v) { this.#x = v; } get() { return this._v; } }
    let c = new C(); c.set(21); [c.get(), seen];
  `);
  assert.deepEqual(result, [42, ["setter:#x:true"]]);
});

test("decorator: static private method decorator applies at definition", () => {
  let { result } = Iroh.trace(`
    let seen = [];
    function log(m, ctx) { seen.push(ctx.kind + ":" + ctx.name + ":" + ctx.static + ":" + ctx.private); return m; }
    class C { @log static #m() { return 1; } static get() { return C.#m(); } }
    [C.get(), seen];
  `);
  assert.deepEqual(result, [1, ["method:#m:true:true"]]);
});

test("decorator: private static field decorator initializer transforms the value", () => {
  let { result } = Iroh.trace(`
    function dbl(init, ctx) { return function(v) { return v * 2; }; }
    class C { @dbl static #x = 21; static get() { return C.#x; } }
    C.get();
  `);
  assert.equal(result, 42);
});

test("decorator: returning undefined keeps the original class and method", () => {
  // A decorator that merely observes and returns nothing must not
  // destroy the class or the method (the undefined guard).
  let { result } = Iroh.trace(`
    function log(v, ctx) { /* observes only, returns nothing */ }
    @log class C { @log m() { return 7; } }
    new C().m();
  `);
  assert.equal(result, 7);
});

test("decorator: decorating a constructor is a clear error", () => {
  assert.throws(
    () => Iroh.trace("class C { @dec constructor() {} }"),
    (e) => e instanceof Error && /can't be used with a constructor/.test(e.message)
  );
});

test("decorator: static field decorator may call addInitializer at definition", () => {
  // The decorator runs during class definition (its initializer is
  // inline), so the addInitializer array must already exist then.
  let { result } = Iroh.trace(`
    let inits = [];
    function reg(v, ctx) { ctx.addInitializer(function() { inits.push("static:" + ctx.name); }); return function(init) { return init; }; }
    class C { @reg static x = 1; }
    [C.x, inits];
  `);
  assert.deepEqual(result, [1, ["static:x"]]);
});
