import { OP, INSTR } from "../labels";

import { uid, uBranchHash } from "../utils";
import {
  cloneNode,
  deepMagicPatch,
  resolveCallee,
  parseExpression,
  parseExpressionStatement
} from "../helpers";

let STAGE1 = {};

STAGE1.Program = function(node, patcher) {
  //if (node.magic) return;
  node.magic = true;
  patcher.pushScope(node);
  patcher.stage.BlockStatement(node, patcher, patcher.stage);
  if (patcher.stage === STAGE1) {
    let hash = uBranchHash();
    // create node link
    patcher.nodes[hash] = {
      hash: hash,
      node: cloneNode(node)
    };
    // program frame value id
    let frameValueId = "$$frameValue";
    // patch program frame value debug
    // The completion value of the program is the value of its last
    // expression statement — but a bare block as the last statement
    // used to be skipped, so `{ 1; }` returned undefined instead of 1.
    // Scan backwards for the last expression statement, recursing into
    // trailing blocks (and nested blocks) to find one. Other last
    // statements (declarations, ifs, loops) have an empty completion,
    // so they are skipped the same way the old scan skipped them.
    function lastExpressionStatement(body) {
      for (let ii = body.length - 1; ii >= 0; --ii) {
        let child = body[ii];
        if (child.type === "ExpressionStatement" && !child.magic) return child;
        if (child.type === "BlockStatement") {
          let inner = lastExpressionStatement(child.body);
          if (inner !== null) return inner;
        }
      }
      return null;
    }
    let last = lastExpressionStatement(node.body);
    // only patch the very last expr statement
    if (last !== null) {
      last.expression = {
        magic: true,
        type: "CallExpression",
        callee: {
          magic: true,
          type: "Identifier",
          name: patcher.instance.getLink("DEBUG_PROGRAM_FRAME_VALUE")
        },
        arguments: [
          {
            magic: true,
            type: "AssignmentExpression",
            operator: "=",
            left: parseExpression(frameValueId),
            right: last.expression
          }
        ]
      };
    }
    let end = {
      magic: true,
      type: "CallExpression",
      callee: {
        magic: true,
        type: "Identifier",
        name: patcher.instance.getLink("DEBUG_PROGRAM_LEAVE")
      },
      arguments: [
        parseExpression(hash)
      ]
    };
    let start = {
      magic: true,
      type: "CallExpression",
      callee: {
        magic: true,
        type: "Identifier",
        name: patcher.instance.getLink("DEBUG_PROGRAM_ENTER")
      },
      arguments: [
        parseExpression(hash)
      ]
    };
    let frame = parseExpressionStatement(`var ${frameValueId} = void 0;`);
    end.arguments.push(
      parseExpression(frameValueId)
    );
    node.body.push(end);
    node.body.unshift(start);
    node.body.unshift(frame);
    node.body.unshift(parseExpressionStatement(
      `const ${patcher.instance.key} = Iroh.stages["${patcher.instance.key}"];`
    ));
  }
  patcher.popScope();
};

STAGE1.BlockStatement = function(node, patcher) {
  let body = node.body;
  for (let ii = 0; ii < body.length; ++ii) {
    let child = body[ii];
    //if (child.magic) continue;
    patcher.walk(child, patcher, patcher.stage);
    // Intercept toString for function declarations: a patched function is
    // a different function object than the one the user wrote, so without
    // this `fn.toString()` leaks the instrumented source. Redefine it to
    // return the original source text (taken from the input via the node's
    // original start/end positions).
    // The assignment and member nodes are marked magic so the injection
    // itself stays invisible in traces (no CALL/MEMBER/ASSIGN events for
    // code the user never wrote). The replacement function itself is NOT
    // magic, so it gets the normal treatment — an id, a wrapped return,
    // ENTER/LEAVE — and its frame stays balanced.
    // Covers declarations that are direct children of a block or of the
    // program; declarations used as a bare `if` consequent and function
    // expressions are not covered yet.
    // Guard: STAGE1.BlockStatement is aliased by stages 2, 4, 5, 6 and 8,
    // so this runs once per stage pass — inject the override only once.
    if (child.type === "FunctionDeclaration" && child.id && !child.toStringIntercepted) {
      child.toStringIntercepted = true;
      let original = patcher.instance.input.slice(child.start, child.end);
      let override = {
        type: "ExpressionStatement",
        expression: {
          magic: true,
          type: "AssignmentExpression",
          operator: "=",
          left: {
            magic: true,
            type: "MemberExpression",
            object: { type: "Identifier", name: child.id.name },
            property: { type: "Identifier", name: "toString" },
            computed: false
          },
          right: {
            type: "FunctionExpression",
            id: null,
            params: [],
            body: {
              type: "BlockStatement",
              body: [{
                type: "ReturnStatement",
                argument: { magic: true, type: "Literal", value: original }
              }]
            }
          }
        }
      };
      body.splice(ii + 1, 0, override);
      ii++;
    }
  };
};

STAGE1.MethodDefinition = function(node, patcher) {
  patcher.pushScope(node);
  patcher.walk(node.key, patcher, patcher.stage);
  patcher.walk(node.value, patcher, patcher.stage);
  patcher.popScope();
};

STAGE1.FunctionDeclaration = function(node, patcher) {
  // dont touch
  if (node.magic) {
    patcher.pushScope(node);
    // just walk
    if (node.id !== null) patcher.walk(node.id, patcher, patcher.stage);
    node.params.map((param) => { patcher.walk(param, patcher, patcher.stage); });
    patcher.walk(node.body, patcher, patcher.stage);
    patcher.popScope();
    return;
  }
  node.magic = true;
  patcher.pushScope(node);
  // Anonymous default exports (`export default function() {}`) have
  // no id: give them a synthetic one, the same way FunctionExpression
  // does, so the patcher never reads `node.id.name` of null. The
  // export still binds the function as the default; only its recorded
  // name is synthetic. The uid is consumed only for the anonymous
  // case, so named declarations keep their exact generated names.
  let name;
  if (node.id === null) {
    name = "$$ANON_" + uid();
    node.id = {
      magic: true,
      type: "Identifier",
      name: name
    };
  }
  name = node.id.name;
  patcher.symbols[name] = cloneNode(node);
  patcher.walk(node.id, patcher, patcher.stage);
  node.params.map((param) => { patcher.walk(param, patcher, patcher.stage); });
  patcher.walk(node.body, patcher, patcher.stage);
  patcher.popScope();
};

STAGE1.FunctionExpression = function(node, patcher) {
  // dont touch
  if (node.magic) {
    patcher.pushScope(node);
    // just walk
    if (node.id !== null) patcher.walk(node.id, patcher, patcher.stage);
    node.params.map((param) => { patcher.walk(param, patcher, patcher.stage); });
    patcher.walk(node.body, patcher, patcher.stage);
    patcher.popScope();
    return;
  }
  node.magic = true;
  patcher.pushScope(node);
  let name = "$$ANON_" + uid();
  if (node.id === null) {
    node.id = {
      magic: true,
      type: "Identifier",
      name: name
    };
  }
  name = node.id.name;
  patcher.symbols[name] = cloneNode(node);
  patcher.walk(node.id, patcher, patcher.stage);
  node.params.map((param) => { patcher.walk(param, patcher, patcher.stage); });
  patcher.walk(node.body, patcher, patcher.stage);
  patcher.popScope();
};

STAGE1.ArrowFunctionExpression = function(node, patcher) {
  // dont touch
  if (node.magic) {
    // just walk
    patcher.pushScope(node);
    node.params.map((param) => { patcher.walk(param, patcher, patcher.stage); });
    patcher.walk(node.body, patcher, patcher.stage);
    patcher.popScope();
    return;
  }
  node.magic = true;
  patcher.pushScope(node);
  let name = "$$ANON_ARROW_" + uid();
  patcher.symbols[name] = cloneNode(node);
  node.id = {
    magic: true,
    type: "Identifier",
    name: name
  };
  // Arrow functions with an expression body implicitly return it. Convert
  // to a block with a real ReturnStatement so the value is actually
  // returned — and let the normal ReturnStatement handler wrap it with
  // DEBUG_FUNCTION_RETURN, like every other function.
  // (The old code built a DEBUG_FUNCTION_RETURN call into the dead
  // `node.argument` field and left the expression bare in the block, so
  // `x => x * 2` ran but always returned undefined.)
  if (node.body.type !== "BlockStatement") {
    node.expression = false;
    node.body = {
      magic: true,
      type: "BlockStatement",
      body: [{
        type: "ReturnStatement",
        argument: node.body
      }]
    };
  }
  node.params.map((param) => { patcher.walk(param, patcher, patcher.stage); });
  patcher.walk(node.body, patcher, patcher.stage);
  patcher.popScope();
};

STAGE1.CallExpression = function(node, patcher) {
  // patched in node, ignore
  if (node.magic) {
    patcher.walk(node.callee, patcher, patcher.stage);
    node.arguments.map((arg) => {
      patcher.walk(arg, patcher, patcher.stage);
    });
    return;
  }
  // A constructor `super(...)` call is stage5's job (it records the
  // super index on the enclosing function and rewrites the arguments
  // through DEBUG_SUPER). Stage1 must not rewrite it: resolveCallee
  // would return the bare `super` node as the call object, and bare
  // `super` as an argument is a SyntaxError ("'super' keyword
  // unexpected here"). Walk the arguments so nested expressions are
  // still patched, but leave the call itself alone and do not set
  // magic — stage5 needs magic false to claim it.
  if (node.callee && node.callee.type === "Super") {
    patcher.walk(node.callee, patcher, patcher.stage);
    node.arguments.map((arg) => {
      patcher.walk(arg, patcher, patcher.stage);
    });
    return;
  }
  node.magic = true;
  patcher.walk(node.callee, patcher, patcher.stage);
  node.arguments.map((arg) => {
    patcher.walk(arg, patcher, patcher.stage);
  });
  let hash = uBranchHash();
  // create node link
  patcher.nodes[hash] = {
    hash: hash,
    node: cloneNode(node)
  };
  let callee = resolveCallee(node.callee);
  // A `super.m(...)` call: `super` is not a value and cannot be passed
  // bare as the call object (SyntaxError, same as above). The receiver
  // of a super call is `this`, and the callable is the member
  // expression itself — `super.m` as an argument is a valid
  // SuperProperty read. DEBUG_FUNCTION_CALL treats a function `call`
  // argument as the callee and applies it to `object`, which is the
  // same shape the private-method branch below already uses.
  let isSuperCall = node.callee.type === "MemberExpression" &&
    node.callee.object.type === "Super";
  if (isSuperCall) {
    callee = parseExpression("this");
  }
  let call = {
    magic: true,
    type: "CallExpression",
    callee: {
      magic: true,
      type: "Identifier",
      name: patcher.instance.getLink("DEBUG_FUNCTION_CALL")
    },
    arguments: [
      parseExpression(hash),
      parseExpression("this"),
      callee,
      (() => {
        if (node.callee.type === "MemberExpression") {
          // super method call (`super.m()`): pass the member expression
          // itself as the callee (see above) — `super.m` reads the
          // parent method, and DEBUG_FUNCTION_CALL applies it to `this`.
          if (node.callee.object.type === "Super") {
            return node.callee;
          }
          let property = node.callee.property;
          // identifier
          if (property.type === "Identifier") {
            if (node.callee.computed) {
              return {
                magic: true,
                type: "Identifier",
                name: property.name
              };
            }
            return ({
              magic: true,
              type: "Literal",
              value: property.name
            });
          }
          // private method call (`this.#reset()`): the method cannot be
          // looked up by string — `this["reset"]` is undefined, private
          // members only exist behind `#`. Pass the member expression
          // itself as the callee, so DEBUG_FUNCTION_CALL receives the
          // actual function. (Plain private *reads* use the literal
          // path in the MemberExpression handler instead.)
          if (property.type === "PrivateIdentifier") {
            return node.callee;
          }
          return property;
        }
        return parseExpression("null");
      })(),
      {
        magic: true,
        type: "ArrayExpression",
        elements: [...node.arguments]
      }
    ]
  };
  for (let key in call) {
    if (!call.hasOwnProperty(key)) continue;
    node[key] = call[key];
  };
};

STAGE1.ReturnStatement = function(node, patcher) {
  if (node.magic) return;
  let hash = uBranchHash();
  // create node link
  patcher.nodes[hash] = {
    hash: hash,
    node: cloneNode(node)
  };
  node.magic = true;
  let arg = cloneNode(node.argument);
  if (arg !== null) patcher.walk(arg, patcher, patcher.stage);
  let scope = patcher.scope.getReturnContext();
  let name = parseExpression(`"${scope.node.id.name}"`);
  node.argument = {
    magic: true,
    type: "CallExpression",
    callee: {
      magic: true,
      type: "Identifier",
      name: patcher.instance.getLink("DEBUG_FUNCTION_RETURN")
    },
    arguments: [
      parseExpression(hash),
      name
    ]
  };
  if (arg !== null) {
    node.argument.arguments.push(arg);
  }
};

STAGE1.BreakStatement = function(node, patcher) {
  if (node.magic) return;
  let hash = uBranchHash();
  // create node link
  patcher.nodes[hash] = {
    hash: hash,
    node: cloneNode(node)
  };
  let label = parseExpression(
    node.label ? `"${node.label.name}"` : "null"
  );
  let expr = {
    magic: true,
    start: 0, end: 0,
    type: "IfStatement",
    test: {
      magic: true,
      type: "CallExpression",
      callee: {
        magic: true,
        type: "Identifier",
        name: patcher.instance.getLink("DEBUG_BREAK")
      },
      arguments: [
        parseExpression(hash),
        label,
        parseExpression("this")
      ]
    },
    consequent: {
      magic: true,
      type: "BreakStatement",
      label: node.label
    },
    alternate: null
  };
  for (let key in expr) {
    if (!expr.hasOwnProperty(key)) continue;
    node[key] = expr[key];
  };
  node.magic = true;
};

STAGE1.ContinueStatement = function(node, patcher) {
  if (node.magic) return;
  let hash = uBranchHash();
  // create node link
  patcher.nodes[hash] = {
    hash: hash,
    node: cloneNode(node)
  };
  if (node.label) patcher.walk(node.label, patcher, patcher.stage);
  let label = parseExpression(
    node.label ? `"${node.label.name}"` : "null"
  );
  let expr = {
    magic: true,
    start: 0, end: 0,
    type: "IfStatement",
    test: {
      type: "CallExpression",
      callee: {
        magic: true,
        type: "Identifier",
        name: patcher.instance.getLink("DEBUG_CONTINUE")
      },
      arguments: [
        parseExpression(hash),
        label,
        parseExpression("this")
      ]
    },
    consequent: {
      magic: true,
      type: "ContinueStatement",
      label: node.label
    },
    alternate: null
  };
  for (let key in expr) {
    if (!expr.hasOwnProperty(key)) continue;
    node[key] = expr[key];
  };
  node.magic = true;
};

// One DEBUG_VAR_DECLARE call: DECLARE(hash, "name").
function varDeclareCall(patcher, hash, name) {
  return {
    magic: true,
    type: "CallExpression",
    callee: {
      magic: true,
      type: "Identifier",
      name: patcher.instance.getLink("DEBUG_VAR_DECLARE")
    },
    arguments: [
      parseExpression(hash),
      {
        magic: true,
        type: "Literal",
        value: name,
        raw: `"${name}"`
      }
    ]
  };
}

// One DEBUG_VAR_INIT call: INIT(ihash, DECLARE(...), value).
function varInitCall(patcher, ihash, declareCall, value) {
  return {
    magic: true,
    type: "CallExpression",
    callee: {
      magic: true,
      type: "Identifier",
      name: patcher.instance.getLink("DEBUG_VAR_INIT")
    },
    arguments: [
      parseExpression(ihash),
      declareCall,
      value
    ]
  };
}

// One DECLARE+INIT pair per destructured loop binding, as
// ExpressionStatements to run at the top of each iteration. The
// language already destructures the iteration value into the
// bindings, so each INIT's value is just the bound identifier — no
// temp, no member reads. Callers wrap these around the original
// body in a fresh block (rather than unshifting them into it) so a
// body block that redeclares a bound name (`{ let a = …; }`) does
// not put the INIT read in that declaration's TDZ.
function loopDestructuringInits(patcher, ihash, declClone, bindings) {
  let stmts = [];
  for (let bi = 0; bi < bindings.length; ++bi) {
    let binding = bindings[bi];
    let bhash = uBranchHash();
    patcher.nodes[bhash] = {
      hash: bhash,
      node: declClone
    };
    let declare = varDeclareCall(patcher, bhash, binding.name);
    let value = {
      magic: true,
      type: "Identifier",
      name: binding.name
    };
    stmts.push({
      magic: true,
      type: "ExpressionStatement",
      expression: varInitCall(patcher, ihash, declare, value)
    });
  }
  return stmts;
}

// If a computed pattern key should be evaluated once into a temp
// for this declaration, return the temp Identifier for it (the
// caller evaluates the registered key expressions once, as extra
// arguments of the declaration IIFE — see VariableDeclaration);
// otherwise return the key unchanged. Literal keys have no side
// effects and are never temped. The same key node always maps to
// the same temp, so a key shared by a binding's member step and an
// object rest's exclusion list is still evaluated only once.
// `keyTemps` is { list: [{ name, key }], byNode: Map } or null
// (loop heads pass null: their bindings read the bound identifier
// directly and never build value expressions from the steps).
function tempifyPatternKey(key, computed, keyTemps) {
  if (!computed || !keyTemps || key.type === "Literal") return key;
  if (keyTemps.byNode.has(key)) return keyTemps.byNode.get(key);
  let name = "$$irohKey" + uid();
  let ident = { magic: true, type: "Identifier", name: name };
  keyTemps.byNode.set(key, ident);
  keyTemps.list.push({ name: name, key: key });
  return ident;
}

// Collect the identifiers bound by a destructuring pattern. `base`
// is the member steps from the destructured value to the value this
// pattern destructures. Each entry is
// { name, steps, guards, rest, index }:
// - steps: [{ key, computed }] member steps from the temp holding
//   the whole init value (`{a: {b}}` gives b the steps [a, b]).
// - guards: [{ value, after }] — one per AssignmentPattern default
//   wrapping the binding, outermost last. The value is the
//   base-so-far with the default substituted when — and only
//   when — it is `undefined` once `after` steps have been applied
//   (see patternBaseValue for the guard's shape), then the
//   remaining steps apply on top, so nested defaults
//   (`{a: {b = 2} = {}}`) each guard their own level instead of
//   the outer default overwriting the inner one (the round-3.1
//   follow-up: a single fallback slot let the outer Assignment-
//   Pattern clobber the inner, and the reported VAR_INIT value
//   came out as the outer default — or undefined — instead of
//   the value the binding actually received).
// - rest: "array" (`...r` in an ArrayPattern, value `base.slice(i)`)
//   or "object" (`...r` in an ObjectPattern, value a copy of `base`
//   with the sibling keys deleted — see objectRestValue). An object
//   rest binding also carries `excluded`, the sibling keys at its
//   level as [{ key, computed }] (the key, not the bound name:
//   `{a: b, ...r}` excludes `a`).
function collectPatternBindings(pattern, base, out, keyTemps) {
  if (pattern.type === "Identifier") {
    out.push({ name: pattern.name, steps: base, guards: [], rest: null, index: 0 });
    return;
  }
  if (pattern.type === "AssignmentPattern") {
    let before = out.length;
    collectPatternBindings(pattern.left, base, out, keyTemps);
    for (let ii = before; ii < out.length; ++ii) {
      out[ii].guards.push({ value: pattern.right, after: base.length });
    }
    return;
  }
  if (pattern.type === "ObjectPattern") {
    for (let ii = 0; ii < pattern.properties.length; ++ii) {
      let prop = pattern.properties[ii];
      if (prop.type === "RestElement") {
        if (prop.argument.type === "Identifier") {
          // Sibling keys the rest value must exclude: every other
          // property's key at this level.
          let excluded = [];
          for (let jj = 0; jj < pattern.properties.length; ++jj) {
            let sibling = pattern.properties[jj];
            if (sibling.type === "RestElement") continue;
            let computed = !!sibling.computed || sibling.key.type !== "Identifier";
            excluded.push({ key: tempifyPatternKey(sibling.key, computed, keyTemps), computed: computed });
          }
          out.push({ name: prop.argument.name, steps: base, guards: [], rest: "object", index: 0, excluded: excluded });
        } else {
          collectPatternBindings(prop.argument, base, out, keyTemps);
        }
        continue;
      }
      // A Literal key (`{"a-b": v}`) or a computed key needs a
      // computed member access; a plain Identifier key is a dot read.
      let computed = !!prop.computed || prop.key.type !== "Identifier";
      collectPatternBindings(prop.value, base.concat([{ key: tempifyPatternKey(prop.key, computed, keyTemps), computed: computed }]), out, keyTemps);
    }
    return;
  }
  if (pattern.type === "ArrayPattern") {
    for (let ii = 0; ii < pattern.elements.length; ++ii) {
      let el = pattern.elements[ii];
      if (el === null) continue; // hole
      if (el.type === "RestElement") {
        if (el.argument.type === "Identifier") {
          out.push({ name: el.argument.name, steps: base, guards: [], rest: "array", index: ii });
        } else {
          collectPatternBindings(el.argument, base, out, keyTemps);
        }
        continue;
      }
      collectPatternBindings(el, base.concat([{
        key: { magic: true, type: "Literal", value: ii },
        computed: true
      }]), out, keyTemps);
    }
    return;
  }
}

// The value expression for one collected binding, read off the temp
// identifier `tmp` holding the whole init value: `tmp` plus the
// member steps, with each AssignmentPattern default (binding.guards)
// applied at the level it guards — a guard with `after: k` wraps
// the expression once k steps have been read, and a guard with
// `after: 0` wraps the whole value, as before.
//
// A guard substitutes its default ONLY when the value it guards is
// `undefined`: that is when a JS destructuring default fires. The
// guard used to be a `??` wrap, but `??` also fires on `null`, so
// `let {a = 1} = {a: null}` reported VAR_INIT 1 while the program
// bound `null` (Live Test #1 defect D2). The guard is now an IIFE
// in the objectRestValue idiom — ((v) => v === void 0 ? def : v)
// (expr) — so the guarded expression is still evaluated exactly
// once, the comparison is against `void 0` (immune to a user
// binding named `undefined`), and the default expression is only
// evaluated when it is actually taken.
function patternBaseValue(tmp, binding) {
  let expr = {
    magic: true,
    type: "Identifier",
    name: tmp
  };
  let guards = binding.guards || [];
  let applyGuards = function(count) {
    for (let gi = 0; gi < guards.length; ++gi) {
      if (guards[gi].after === count) {
        let guardParam = "$$irohGuard" + uid();
        // A fresh node per slot (params / test / alternate): the
        // tree walkers treat each node object as one tree position.
        let guardIdent = function() {
          return {
            magic: true,
            type: "Identifier",
            name: guardParam
          };
        };
        expr = {
          magic: true,
          type: "CallExpression",
          callee: {
            magic: true,
            type: "ArrowFunctionExpression",
            id: null,
            params: [guardIdent()],
            body: {
              magic: true,
              type: "ConditionalExpression",
              test: {
                magic: true,
                type: "BinaryExpression",
                operator: "===",
                left: guardIdent(),
                right: {
                  magic: true,
                  type: "UnaryExpression",
                  operator: "void",
                  prefix: true,
                  argument: {
                    magic: true,
                    type: "Literal",
                    value: 0,
                    raw: "0"
                  }
                }
              },
              consequent: guards[gi].value,
              alternate: guardIdent()
            },
            generator: false,
            async: false,
            expression: true
          },
          arguments: [expr]
        };
      }
    }
  };
  for (let ii = 0; ii < binding.steps.length; ++ii) {
    let step = binding.steps[ii];
    expr = {
      magic: true,
      type: "MemberExpression",
      object: expr,
      property: step.key,
      computed: step.computed
    };
    applyGuards(ii + 1);
  }
  applyGuards(0);
  return expr;
}

// Value expression for an object-rest binding (`...rest`): a copy
// of the destructured object with the sibling keys removed, built
// as an IIFE over the base value so the source object is read once:
// ((o) => { var r = {...o}; delete r.k; ...; return r; })(base).
// Spread copies own enumerable string and symbol keys, like rest
// itself; the keys are deleted off the fresh copy, so deleting
// always succeeds. Computed sibling keys arrive here as the shared
// per-declaration temps (see tempifyPatternKey), so the `delete`
// reads a temp instead of evaluating the key a second time. One
// known gap vs the real destructuring remains: a throwing getter
// on an excluded key is read by the spread where the real
// destructuring never reads it — only matters for programs whose
// getters have side effects.
function objectRestValue(tmp, binding) {
  let base = patternBaseValue(tmp, binding);
  let src = "$$irohRestSrc" + uid();
  let dst = "$$irohRestDst" + uid();
  let body = [{
    magic: true,
    type: "VariableDeclaration",
    kind: "var",
    declarations: [{
      magic: true,
      type: "VariableDeclarator",
      id: {
        magic: true,
        type: "Identifier",
        name: dst
      },
      init: {
        magic: true,
        type: "ObjectExpression",
        properties: [{
          magic: true,
          type: "SpreadElement",
          argument: {
            magic: true,
            type: "Identifier",
            name: src
          }
        }]
      }
    }]
  }];
  let excluded = binding.excluded || [];
  for (let ii = 0; ii < excluded.length; ++ii) {
    // Clone the key out of the user AST and magic the whole clone:
    // a raw Identifier key would be re-instrumented by later stages.
    let key = cloneNode(excluded[ii].key);
    deepMagicPatch(key);
    body.push({
      magic: true,
      type: "ExpressionStatement",
      expression: {
        magic: true,
        type: "UnaryExpression",
        operator: "delete",
        prefix: true,
        argument: {
          magic: true,
          type: "MemberExpression",
          object: {
            magic: true,
            type: "Identifier",
            name: dst
          },
          property: key,
          computed: excluded[ii].computed
        }
      }
    });
  }
  body.push({
    magic: true,
    type: "ReturnStatement",
    argument: {
      magic: true,
      type: "Identifier",
      name: dst
    }
  });
  return {
    magic: true,
    type: "CallExpression",
    callee: {
      magic: true,
      type: "ArrowFunctionExpression",
      id: null,
      params: [{
        magic: true,
        type: "Identifier",
        name: src
      }],
      body: {
        magic: true,
        type: "BlockStatement",
        body: body
      },
      generator: false,
      async: false,
      expression: false
    },
    arguments: [base]
  };
}

// The value expression for one collected binding. An object-rest
// binding now gets one too (objectRestValue), so its DECLARE is
// followed by a VAR_INIT like every other binding.
function patternBindingValue(tmp, binding) {
  if (binding.rest === "object") return objectRestValue(tmp, binding);
  let expr = patternBaseValue(tmp, binding);
  if (binding.rest === "array") {
    expr = {
      magic: true,
      type: "CallExpression",
      callee: {
        magic: true,
        type: "MemberExpression",
        object: expr,
        property: {
          magic: true,
          type: "Identifier",
          name: "slice"
        },
        computed: false
      },
      arguments: [{
        magic: true,
        type: "Literal",
        value: binding.index
      }]
    };
  }
  return expr;
}

STAGE1.VariableDeclaration = function(node, patcher) {
  if (node.magic) return;
  let ihash = uBranchHash();
  // create node link
  let clone = cloneNode(node);
  patcher.nodes[ihash] = {
    hash: ihash,
    node: clone
  };
  node.magic = true;
  let decls = node.declarations;
  // walk
  for (let ii = 0; ii < decls.length; ++ii) {
    patcher.walk(decls[ii], patcher, patcher.stage);
  };
  // patch
  for (let ii = 0; ii < decls.length; ++ii) {
    let decl = decls[ii];
    let declClone = clone.declarations[ii];
    if (decl.magic) continue;
    let init = decl.init;
    decl.magic = true;
    // Destructuring declarations (`let {a} = {...}`, `const [x] = [...]`):
    // decl.id is a pattern, not an Identifier, so decl.id.name is
    // undefined and the old code emitted one VAR_DECLARE/VAR_INIT
    // named "undefined" carrying the whole RHS as its value. Emit one
    // pair per bound identifier instead, with the extracted value.
    // The RHS is evaluated exactly once: it is passed as the argument
    // of an arrow IIFE whose parameter holds it, and each binding's
    // INIT reads its member off that parameter. The IIFE returns the
    // parameter, so the declaration still destructures the RHS value.
    // (A `for (let {a} of …)` / `for (let {a} in …)` declarator has
    // no init to wrap, so it is handled separately in the loop
    // handlers below; `let {} = x` binds nothing and is left
    // unwrapped.)
    if ((decl.id.type === "ObjectPattern" || decl.id.type === "ArrayPattern") && init !== null) {
      let bindings = [];
      // Computed pattern keys are registered as temps so each is
      // evaluated exactly once — as an extra IIFE argument below —
      // and shared by every synthetic reader (the binding's own
      // member step and any object rest's exclusion delete).
      let keyTemps = { list: [], byNode: new Map() };
      collectPatternBindings(decl.id, [], bindings, keyTemps);
      if (bindings.length === 0) continue;
      let tmp = "$$irohDestr" + uid();
      let seq = [];
      for (let bi = 0; bi < bindings.length; ++bi) {
        let binding = bindings[bi];
        let bhash = uBranchHash();
        patcher.nodes[bhash] = {
          hash: bhash,
          node: declClone
        };
        let declare = varDeclareCall(patcher, bhash, binding.name);
        let value = patternBindingValue(tmp, binding);
        seq.push(varInitCall(patcher, ihash, declare, value));
      }
      seq.push({
        magic: true,
        type: "Identifier",
        name: tmp
      });
      let iifeParams = [{
        magic: true,
        type: "Identifier",
        name: tmp
      }];
      let iifeArgs = [init];
      for (let ki = 0; ki < keyTemps.list.length; ++ki) {
        iifeParams.push({
          magic: true,
          type: "Identifier",
          name: keyTemps.list[ki].name
        });
        // Clone the key out of the user AST and magic the whole
        // clone: the synthetic copy is evaluated for its value
        // only and must not be re-instrumented by later stages
        // (the same treatment objectRestValue gives its keys).
        let keyClone = cloneNode(keyTemps.list[ki].key);
        deepMagicPatch(keyClone);
        iifeArgs.push(keyClone);
      }
      decl.init = {
        magic: true,
        type: "CallExpression",
        callee: {
          magic: true,
          type: "ArrowFunctionExpression",
          id: null,
          params: iifeParams,
          body: {
            magic: true,
            type: "SequenceExpression",
            expressions: seq
          },
          generator: false,
          async: false,
          expression: true
        },
        arguments: iifeArgs
      };
      continue;
    }
    let dhash = uBranchHash();
    // create node link
    patcher.nodes[dhash] = {
      hash: dhash,
      node: declClone
    };
    decl.init = {
      magic: true,
      type: "CallExpression",
      callee: {
        magic: true,
        type: "Identifier",
        name: patcher.instance.getLink("DEBUG_VAR_INIT")
      },
      arguments: [
        parseExpression(ihash),
        // fire declaration instant by placing a call wrapper around
        // then assign its value afterwards
        {
          magic: true,
          type: "CallExpression",
          callee: {
            magic: true,
            type: "Identifier",
            name: patcher.instance.getLink("DEBUG_VAR_DECLARE")
          },
          arguments: [
            parseExpression(dhash),
            {
              magic: true,
              type: "Literal",
              value: decl.id.name,
              raw: `"${decl.id.name}"`
            }
          ]
        }
      ]
    };
    if (init !== null) decl.init.arguments.push(init);
  };
};

STAGE1.NewExpression = function(node, patcher) {
  if (node.magic) return;
  node.magic = true;
  patcher.walk(node.callee, patcher, patcher.stage);
  node.arguments.map((arg) => {
    patcher.walk(arg, patcher, patcher.stage);
  });
  let callee = cloneNode(node.callee);
  let args = [
    callee,
    {
      magic: true,
      type: "ArrayExpression",
      elements: [...node.arguments]
    }
  ];
  let hash = uBranchHash();
  // create node link
  patcher.nodes[hash] = {
    hash: hash,
    node: cloneNode(node)
  };

  node.callee = {
    magic: true,
    type: "Identifier",
    name: patcher.instance.getLink("DEBUG_OP_NEW_END")
  };
  node.arguments = [
    parseExpression(hash),
    parseExpression(patcher.instance.key),
    {
      magic: true,
      type: "CallExpression",
      callee: {
        magic: true,
        type: "Identifier",
        name: patcher.instance.getLink("DEBUG_OP_NEW")
      },
      arguments: [
        parseExpression(hash),
        ...args
      ]
    },
  ];
};

STAGE1.ObjectExpression = function(node, patcher) {
  if (node.magic) return;
  let hash = uBranchHash();
  // create node link
  patcher.nodes[hash] = {
    hash: hash,
    node: cloneNode(node)
  };
  node.magic = true;
  node.properties.map((prop) => { patcher.walk(prop, patcher, patcher.stage); });
  let call = {
    magic: true,
    type: "CallExpression",
    callee: {
      magic: true,
      type: "Identifier",
      name: patcher.instance.getLink("DEBUG_ALLOC")
    },
    arguments: [
      parseExpression(hash),
      cloneNode(node)
    ]
  };
  delete node.properties;
  for (let key in call) {
    if (!call.hasOwnProperty(key)) continue;
    node[key] = call[key];
  };
};

STAGE1.MemberExpression = function(node, patcher) {
  if (node.magic) {
    patcher.walk(node.object, patcher, patcher.stage);
    patcher.walk(node.property, patcher, patcher.stage);
    return;
  }
  // `super` is not a value: it is only legal as `super.prop` /
  // `super[expr]`. Decomposing a super member into
  // `DEBUG_MEMBER_EXPR(hash, super, "m").m` passes bare `super` as an
  // argument, which is a SyntaxError. Leave super members native —
  // no MEMBER event fires for the read, and a `super.m()` call is
  // handled by the CallExpression handler instead (receiver `this`,
  // callable the member itself). Same class of problem as the
  // PrivateIdentifier case below.
  if (node.object.type === "Super") {
    patcher.walk(node.object, patcher, patcher.stage);
    patcher.walk(node.property, patcher, patcher.stage);
    return;
  }
  let hash = uBranchHash();
  // create node link
  patcher.nodes[hash] = {
    hash: hash,
    node: cloneNode(node)
  };
  node.magic = true;
  patcher.walk(node.object, patcher, patcher.stage);
  patcher.walk(node.property, patcher, patcher.stage);
  let property = node.property;
  if (node.property.type === "Identifier" || node.property.type === "PrivateIdentifier") {
    // PrivateIdentifier (`this.#x`) must also become a string literal here:
    // passed as a bare argument it is invalid JS (`#x` is only legal after
    // `.` in a member expression), and the outer member below keeps the
    // original PrivateIdentifier node so `.#x` still generates correctly.
    property = {
      magic: true,
      type: "Literal",
      value: property.name
    };
  }
  let call = {
    magic: true,
    type: "CallExpression",
    callee: {
      magic: true,
      type: "Identifier",
      name: patcher.instance.getLink("DEBUG_MEMBER_EXPR")
    },
    arguments: [
      parseExpression(hash),
      node.object,
      property
    ]
  };
  call = {
    magic: true,
    type: "MemberExpression",
    object: call,
    property: node.property
  };
  for (let key in call) {
    if (!call.hasOwnProperty(key)) continue;
    node[key] = call[key];
  };
};

STAGE1.AssignmentExpression = function(node, patcher) {
  if (node.magic) {
    node.left.magic = true;
    patcher.walk(node.left, patcher, patcher.stage);
    patcher.walk(node.right, patcher, patcher.stage);
    return;
  }
  let hash = uBranchHash();
  // create node link
  patcher.nodes[hash] = {
    hash: hash,
    node: cloneNode(node)
  };
  node.magic = true;
  node.left.magic = true;
  let left = node.left;
  let right = node.right;
  // Destructuring assignment (`[a, b] = [b, a]`, `({x} = y)`): the left
  // side is a pattern, not a member or an identifier, so there is nothing
  // for DEBUG_ASSIGN to do — and passing null as its object/property
  // arguments would put literal nulls in the AST and crash the walker.
  // Walk both sides and leave the assignment alone, like the magic path.
  if (left.type !== "MemberExpression" && left.type !== "Identifier") {
    patcher.walk(node.left, patcher, patcher.stage);
    patcher.walk(node.right, patcher, patcher.stage);
    return;
  }
  // Private-field assignment (`this.#count += 1`): DEBUG_ASSIGN does the
  // assignment as `obj[prop]` with prop a string, and `obj["count"]` is a
  // *public* property — a different slot from `#count`. Routing it
  // through DEBUG_ASSIGN would silently write the wrong slot. Leave the
  // native assignment in place (no ASSIGN event for it) and walk both
  // sides so the operands are still traced.
  if (
    left.type === "MemberExpression" &&
    left.property.type === "PrivateIdentifier"
  ) {
    patcher.walk(node.left, patcher, patcher.stage);
    patcher.walk(node.right, patcher, patcher.stage);
    return;
  }
  let operator = node.operator;
  if (operator !== "=") {
    operator = operator.substr(0, operator.length - 1);
  }
  // #object assignment
  let object = null;
  let property = null;
  // skip the last property and manually
  // access it inside the debug function
  if (left.type === "MemberExpression") {
    if (left.property.type === "Identifier") {
      if (left.computed) {
        property = left.property;
      } else {
        property = {
          magic: true,
          type: "Literal",
          value: left.property.name
        };
      }
    } else if (left.property.type === "PrivateIdentifier") {
      // `#x` is only legal after `.` — pass it as a string literal.
      property = {
        magic: true,
        type: "Literal",
        value: left.property.name
      };
    } else {
      property = left.property;
    }
    object = left.object;
  }
  // identifier based assignment
  // fixed up below by turning into assign expr again
  else if (left.type === "Identifier") {
    object = left;
    property = parseExpression(null);
  }
  let call = {
    magic: true,
    type: "CallExpression",
    callee: {
      magic: true,
      type: "Identifier",
      name: patcher.instance.getLink("DEBUG_ASSIGN")
    },
    arguments: [
      parseExpression(hash),
      parseExpression(OP[operator]),
      (
        left.type === "Identifier" ?
        parseExpression(`"${left.name}"`) :
        object
      ),
      property,
      right
    ]
  };
  // #identifier assignment
  if (left.type === "Identifier") {
    call = {
      magic: true,
      type: "AssignmentExpression",
      operator: node.operator,
      left: object,
      right: call
    };
  }
  patcher.walk(node.left, patcher, patcher.stage);
  patcher.walk(node.right, patcher, patcher.stage);
  for (let key in call) {
    if (!call.hasOwnProperty(key)) continue;
    node[key] = call[key];
  };
};

STAGE1.UpdateExpression = function(node, patcher) {
  if (node.magic) {
    patcher.walk(node.argument, patcher, patcher.stage);
    return;
  }
  node.magic = true;
  patcher.walk(node.argument, patcher, patcher.stage);
  let hash = uBranchHash();
  // create node link
  let clone = cloneNode(node);
  patcher.nodes[hash] = {
    hash: hash,
    node: clone
  };
  let arg = node.argument;
  let operator = node.operator;
  // #object assignment
  let object = null;
  let property = null;
  // skip the last property and manually
  // access it inside the debug function
  if (arg.type === "MemberExpression") {
    if (arg.property.type === "Identifier") {
      if (arg.computed) {
        property = arg.property;
      } else {
        property = {
          magic: true,
          type: "Literal",
          value: arg.property.name
        };
      }
    } else {
      property = arg.property;
    }
    object = arg.object;
  }
  // identifier based assignment
  // fixed up below by turning into assign expr again
  else if (arg.type === "Identifier") {
    object = arg;
    property = parseExpression(null);
  }
  let call = {
    magic: true,
    type: "CallExpression",
    callee: {
      magic: true,
      type: "Identifier",
      name: patcher.instance.getLink("DEBUG_UPDATE")
    },
    arguments: [
      parseExpression(hash),
      parseExpression(OP[operator]),
      clone,
      parseExpression(node.prefix)
    ]
  };
  for (let key in call) {
    if (!call.hasOwnProperty(key)) continue;
    node[key] = call[key];
  };
};

STAGE1.ArrayExpression = function(node, patcher) {
  if (node.magic) return;
  let hash = uBranchHash();
  // create node link
  patcher.nodes[hash] = {
    hash: hash,
    node: cloneNode(node)
  };
  node.magic = true;
  node.elements.map((el) => { if (el !== null) patcher.walk(el, patcher, patcher.stage); });
  let call = {
    magic: true,
    type: "CallExpression",
    callee: {
      magic: true,
      type: "Identifier",
      name: patcher.instance.getLink("DEBUG_ALLOC")
    },
    arguments: [
      parseExpression(hash),
      cloneNode(node)
    ]
  };
  delete node.elements;
  for (let key in call) {
    if (!call.hasOwnProperty(key)) continue;
    node[key] = call[key];
  };
};

STAGE1.Literal = function(node, patcher) {
  if (node.magic) return;
  let hash = uBranchHash();
  let clone = cloneNode(node);
  // create node link
  patcher.nodes[hash] = {
    hash: hash,
    node: clone
  };
  node.magic = true;
  let call = {
    magic: true,
    type: "CallExpression",
    callee: {
      magic: true,
      type: "Identifier",
      name: patcher.instance.getLink("DEBUG_LITERAL")
    },
    arguments: [
      parseExpression(hash),
      clone
    ]
  };
  for (let key in call) {
    if (!call.hasOwnProperty(key)) continue;
    node[key] = call[key];
  };
};

STAGE1.ForStatement = function(node, patcher) {
  if (!node.hasOwnProperty("labels")) node.labels = [];
  patcher.pushScope(node);
  if (node.test) patcher.walk(node.test, patcher, patcher.stage);
  if (node.init) patcher.walk(node.init, patcher, patcher.stage);
  if (node.update) patcher.walk(node.update, patcher, patcher.stage);
  patcher.walk(node.body, patcher, patcher.stage);
  patcher.popScope();
};

// Destructured loop-head bindings (`for (let {a} of …)`,
// `for (let [x] in …)`): the loop head is marked magic in the
// handlers below and never reaches VariableDeclaration, so without
// this no VAR_DECLARE fires at all — not even the Fix C path, which
// needs an init to wrap. Collect the bindings first (before the
// head is marked magic, so the node links are clean); the caller
// emits one DECLARE+INIT per binding per iteration around the
// body. Returns null when the head binds no pattern identifiers.
// An assignment-pattern head (`for ({a} of …)`, no declaration)
// collects the same way: the language still destructures each
// iteration value into the bindings before the body runs, so the
// per-iteration DECLARE+INIT (whose value is the bound identifier)
// applies unchanged. Without this the assignment head ran in
// silence — the bindings changed every iteration and no VAR event
// said so.
function loopHeadBindings(node, patcher) {
  let left = node.left;
  let pattern = null;
  let declClone = null;
  if (left && left.type === "VariableDeclaration" && left.declarations.length === 1) {
    let decl = left.declarations[0];
    if (decl.id.type !== "ObjectPattern" && decl.id.type !== "ArrayPattern") return null;
    pattern = decl.id;
    declClone = cloneNode(decl);
  } else if (left && (left.type === "ObjectPattern" || left.type === "ArrayPattern")) {
    pattern = left;
    declClone = cloneNode(left);
  } else {
    return null;
  }
  let found = [];
  collectPatternBindings(pattern, [], found);
  if (found.length === 0) return null;
  let ihash = uBranchHash();
  patcher.nodes[ihash] = {
    hash: ihash,
    node: cloneNode(left)
  };
  return { bindings: found, ihash: ihash, declClone: declClone };
}

// Wrap a loop body with the per-iteration DECLARE+INIT statements
// for a destructured head collected by loopHeadBindings. A bare
// function declaration as the loop body cannot be wrapped in a
// block without changing its scoping (Annex B), so that corner
// keeps the old behaviour — no VAR events — instead of silently
// changing what the program means.
function wrapLoopBodyWithInits(node, patcher, head) {
  if (head === null) return;
  if (node.body.type === "FunctionDeclaration") return;
  let stmts = loopDestructuringInits(patcher, head.ihash, head.declClone, head.bindings);
  stmts.push(node.body);
  node.body = {
    magic: true,
    type: "BlockStatement",
    body: stmts
  };
}

STAGE1.ForInStatement = function(node, patcher) {
  // Same destructuring handling as for-of (round 3.1 follow-up:
  // for-in heads were walked past in silence, so
  // `for (let {a} in …)` emitted no VAR events at all).
  let head = loopHeadBindings(node, patcher);
  node.left.magic = true;
  patcher.pushScope(node);
  patcher.walk(node.left, patcher, patcher.stage);
  patcher.walk(node.right, patcher, patcher.stage);
  patcher.walk(node.body, patcher, patcher.stage);
  patcher.popScope();
  wrapLoopBodyWithInits(node, patcher, head);
};

STAGE1.ForOfStatement = function(node, patcher) {
  let head = loopHeadBindings(node, patcher);
  node.left.magic = true;
  patcher.pushScope(node);
  patcher.walk(node.left, patcher, patcher.stage);
  patcher.walk(node.right, patcher, patcher.stage);
  patcher.walk(node.body, patcher, patcher.stage);
  patcher.popScope();
  wrapLoopBodyWithInits(node, patcher, head);
};

STAGE1.WhileStatement = function(node, patcher) {
  patcher.pushScope(node);
  if (node.test) patcher.walk(node.test, patcher, patcher.stage);
  patcher.walk(node.body, patcher, patcher.stage);
  patcher.popScope();
};

STAGE1.DoWhileStatement = function(node, patcher) {
  patcher.pushScope(node);
  if (node.test) patcher.walk(node.test, patcher, patcher.stage);
  patcher.walk(node.body, patcher, patcher.stage);
  patcher.popScope();
};

export default STAGE1;
