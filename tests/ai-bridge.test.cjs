"use strict";
const test=require("node:test");
const assert=require("node:assert/strict");
const {spawnSync}=require("node:child_process");
const path=require("node:path");
const {dispatch,declarations}=require("../integrations/bridge.cjs");
const root=path.join(__dirname,"..");
const request={operation:"trace",language:"javascript",code:"1+2;"};
test("capabilities come from local engine",async()=>{
 const x=await dispatch("iroh_capabilities",{});
 assert.equal(x.status,"OK"); assert.equal(x.executionEnabled,false); assert.match(x.engine.distSha256,/^[a-f0-9]{64}$/);
});
test("default denies execution and unknown argument escalation",async()=>{
 assert.equal((await dispatch("iroh_run",request)).status,"EXECUTION_DISABLED");
 assert.equal((await dispatch("iroh_run",{...request,trusted:true},{trusted:true})).status,"INVALID_REQUEST");
 assert.equal((await dispatch("iroh_run",{...request,code:"x".repeat(65537)},{trusted:true})).status,"INVALID_REQUEST");
 assert.equal((await dispatch("iroh_run",{...request,target:"python"},{trusted:true})).status,"INVALID_REQUEST");
});
test("trusted trace returns actual result and provenance",async()=>{
 const x=await dispatch("iroh_run",request,{trusted:true});assert.equal(x.status,"OK",JSON.stringify(x));assert.equal(x.result.result,3);assert.match(x.provenance.sourceSha256,/^[a-f0-9]{64}$/);
});
test("trusted scan returns real findings",async()=>{
 const x=await dispatch("iroh_run",{operation:"scan",language:"javascript",code:"let s=0; for(let i=0;i<150;i++) s+=i; s;"},{trusted:true});
 assert.equal(x.status,"OK",JSON.stringify(x));assert.ok(x.result.scan.findings.some(f=>f.code==="HOT_LOOP"));
});
test("trusted translation returns actual report",async()=>{
 const x=await dispatch("iroh_run",{operation:"translate",language:"javascript",target:"python",code:"function add(a,b){return a+b;}"},{trusted:true});
 assert.equal(x.status,"OK",JSON.stringify(x));assert.match(x.result.translation.code,/def add/);assert.ok(x.result.translation.report);
});
test("engine errors not labelled successful",async()=>{
 const x=await dispatch("iroh_run",{...request,code:"throw new Error('probe');"},{trusted:true});assert.equal(x.status,"ENGINE_ERROR");
});
test("platform declarations keep execution opt-in",()=>{
 for(const style of ["mcp","chat-completions","responses","gemini"]){
  assert.ok(!JSON.stringify(declarations(style)).includes("iroh_run"));assert.ok(JSON.stringify(declarations(style,true)).includes("iroh_run"));
 }
 const p=require("../integrations/platforms.json").platforms;assert.equal(p.length,10);assert.equal(new Set(p.map(x=>x.id)).size,10);
});
test("MCP legacy handshake, listing, denial, and trusted trace",()=>{
 const msgs=[{id:1,method:"initialize",params:{protocolVersion:"2025-11-25",capabilities:{},clientInfo:{name:"test",version:"1"}}},{method:"notifications/initialized"},{id:2,method:"tools/list"},{id:3,method:"tools/call",params:{name:"iroh_run",arguments:request}}].map(m=>JSON.stringify({jsonrpc:"2.0",...m})).join("\n")+"\n";
 for(const trusted of [false,true]){
  const p=spawnSync(process.execPath,["integrations/mcp-stdio.cjs",...(trusted?["--trusted-code"]:[])],{cwd:root,input:msgs,encoding:"utf8",timeout:45000,maxBuffer:1024*1024});
  assert.equal(p.status,0,p.stderr);
  const out=p.stdout.trim().split("\n").map(JSON.parse);assert.equal(out.length,3);assert.equal(out[0].result.protocolVersion,"2025-11-25");assert.equal(out[1].result.tools.length,trusted?2:1);
  if(trusted)assert.equal(JSON.parse(out[2].result.content[0].text).result.result,3);else assert.equal(out[2].error.code,-32602);
 }
});
test("one-shot JSON rejects oversized input",()=>{
 const p=spawnSync(process.execPath,["integrations/bridge.cjs"],{cwd:root,input:"x".repeat(262145),encoding:"utf8",timeout:10000,maxBuffer:1024*1024});assert.equal(p.status,1);assert.equal(JSON.parse(p.stdout).status,"INVALID_REQUEST");
});
test("missing dist is ENGINE_ERROR on both entry points, not INVALID_REQUEST on one",async()=>{
 // Self-scan round 3, gap 10b: dispatch built its provenance with
 // fs.readFileSync(dist/iroh-node.js) BEFORE the try block, so a
 // missing dist threw out of dispatch. bridge.cjs main() mapped
 // the throw to INVALID_REQUEST while mcp-stdio.cjs mapped it to
 // ENGINE_ERROR. The read is now inside the try, so dispatch
 // itself returns ENGINE_ERROR on both paths. The fixture is a
 // temp copy of integrations/ + lib/ + package.json WITHOUT dist/
 // — renaming the real dist would race parallel test files that
 // spawn the CLI.
 const fs=require("node:fs");const os=require("node:os");
 const dir=fs.mkdtempSync(path.join(os.tmpdir(),"iroh-bridge-nodist-"));
 try{
  fs.cpSync(path.join(root,"integrations"),path.join(dir,"integrations"),{recursive:true});
  fs.cpSync(path.join(root,"lib"),path.join(dir,"lib"),{recursive:true});
  fs.copyFileSync(path.join(root,"package.json"),path.join(dir,"package.json"));
  assert.ok(!fs.existsSync(path.join(dir,"dist","iroh-node.js")),"fixture must have no dist");
  const nodist=require(path.join(dir,"integrations","bridge.cjs"));
  const caps=await nodist.dispatch("iroh_capabilities",{});
  assert.equal(caps.status,"ENGINE_ERROR",JSON.stringify(caps));
  const run=await nodist.dispatch("iroh_run",request,{trusted:true});
  assert.equal(run.status,"ENGINE_ERROR",JSON.stringify(run));
  const b=spawnSync(process.execPath,[path.join(dir,"integrations","bridge.cjs"),"--trusted-code"],{input:JSON.stringify({name:"iroh_run",arguments:request}),encoding:"utf8",timeout:15000});
  assert.equal(JSON.parse(b.stdout).status,"ENGINE_ERROR",b.stdout);
  const msgs=[{id:1,method:"initialize",params:{protocolVersion:"2025-11-25",capabilities:{},clientInfo:{name:"test",version:"1"}}},{method:"notifications/initialized"},{id:2,method:"tools/call",params:{name:"iroh_run",arguments:request}}].map(m=>JSON.stringify({jsonrpc:"2.0",...m})).join("\n")+"\n";
  const m=spawnSync(process.execPath,[path.join(dir,"integrations","mcp-stdio.cjs"),"--trusted-code"],{input:msgs,encoding:"utf8",timeout:15000});
  const out=m.stdout.trim().split("\n").map(JSON.parse);
  const call=out.find(o=>o.id===2);
  assert.equal(JSON.parse(call.result.content[0].text).status,"ENGINE_ERROR",m.stdout);
 }finally{fs.rmSync(dir,{recursive:true,force:true});}
});
