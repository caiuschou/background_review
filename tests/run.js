// Drives the real executable with a fake `claude`. Usage: node tests/run.js [part/parts]
// Tests share nothing, so parts can run at the same time: node tests/run.js 1/4 & node tests/run.js 2/4 ...
const fs = require('fs'), path = require('path'), os = require('os'), assert = require('assert');
const {spawn, spawnSync} = require('child_process');
const exe = path.join(__dirname, '..', 'plugin', 'bin', 'bgreview.exe');
const top = fs.mkdtempSync(path.join(os.tmpdir(), 'bgr 测试 '));
const fake = path.join(top, process.platform === 'win32' ? 'fake.cmd' : 'fake');
const js = path.join(__dirname, 'fake-claude.js');
fs.writeFileSync(fake, process.platform === 'win32' ? `@"${process.execPath}" "${js}" %*\r\n`
  : `#!/bin/sh\nexec "${process.execPath}" "${js}" "$@"\n`, {mode: 0o755});
const sleep = ms => Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, ms);
let count = 0;

function world(extra = {}) {
  const dir = path.join(top, 'w' + ++count), p = (...s) => path.join(dir, ...s);
  fs.mkdirSync(p('proj'), {recursive: true});
  fs.mkdirSync(p('cfg', 'projects', 'x'), {recursive: true});
  const env = {...process.env};
  for (const k of Object.keys(env)) if (/^(CLAUDE|BGREVIEW)/.test(k)) delete env[k];
  Object.assign(env, {CLAUDE_CONFIG_DIR: p('cfg'), CLAUDE_PLUGIN_DATA: p('data'), CLAUDE_PROJECT_DIR: p('proj'),
    BGREVIEW_CLAUDE_BIN: fake, FAKE_LOG: p('call.json'), FAKE_ANSWER: p('answer.txt')}, extra);
  const sid = 'aaaaaaaa-0000-0000-0000-00000000000' + (count % 10), transcript = p('cfg', 'projects', 'x', sid + '.jsonl');
  fs.writeFileSync(transcript, '');
  let msg = 0;
  const w = {p, env, sid, transcript, memory: p('cfg', 'projects', 'x', 'memory'), skills: p('cfg', 'skills'),
    run: (args, input) => spawnSync(exe, args, {env, input, encoding: 'utf8'}),
    hook(ev, more = {}) {
      const r = w.run(['hook', ev], JSON.stringify({session_id: sid, transcript_path: transcript, cwd: p('proj'), ...more}));
      assert.strictEqual(r.status, 0, String(r.error || r.stderr));
      return r.stdout ? JSON.parse(r.stdout) : null;
    },
    rec: o => fs.appendFileSync(transcript, JSON.stringify(o) + '\n'),
    user: text => w.rec({type: 'user', message: {role: 'user', content: text}}),
    tool(name = 'Bash', input = {command: 'ls'}) {
      const id = 'msg_' + ++msg; // one response, split over several records as Claude Code does
      for (const c of [{type: 'text', text: 'working'}, {type: 'tool_use', name, input}, {type: 'tool_use', name: 'Read', input: {}}])
        w.rec({type: 'assistant', message: {id, model: 'claude-main', content: [c]}});
      w.rec({type: 'user', message: {role: 'user', content: [{type: 'tool_result', content: 'result ' + msg}]}});
    },
    state: () => JSON.parse(fs.readFileSync(p('data', 'state', sid + '.json'), 'utf8')),
    answer: a => fs.writeFileSync(p('answer.txt'), typeof a === 'string' ? a : 'Done.\n```json\n' + JSON.stringify(a) + '\n```'),
    log: () => fs.existsSync(p('data', 'bgreview.log')) ? fs.readFileSync(p('data', 'bgreview.log'), 'utf8') : '',
    wait() { for (let i = 0; i < 100; i++) { if (/cost=/.test(w.log()) && !fs.existsSync(p('data', 'locks', sid + '.lock'))) return; sleep(100); } assert.fail('review did not finish: ' + w.log()); },
    call: () => JSON.parse(fs.readFileSync(p('call.json'), 'utf8')),
    started: () => fs.readdirSync(p('data', 'runs')).length > 0 || /cost=/.test(w.log())};
  w.answer({summary: 's', changes: []});
  return w;
}
const SKILL = '---\nname: deploy\ndescription: How to deploy\n---\n1. Build\n';
const skill = (o = {}) => ({kind: 'skill', op: 'create', path: 'deploy/SKILL.md', content: SKILL, reason: 'r', ...o});
const mem = (o = {}) => ({kind: 'memory', op: 'create', path: 'likes-tabs.md', content: 'tabs 中文\n', reason: 'r', ...o});
// Runs one explicit review with the given changes and returns the world afterwards.
function review(changes, extra, prep) {
  const w = world(extra);
  if (prep) prep(w);
  w.hook('prompt', {prompt: '/bgreview:refine look at "tabs"'});
  w.user('hi');
  w.tool();
  w.answer({summary: 'sum', changes});
  w.hook('stop');
  w.wait();
  return w;
}

const only = dir => { const n = fs.readdirSync(dir); assert.strictEqual(n.length, 1, String(n)); return n[0]; };
const put = (w, rel, text) => { const f = path.join(w.skills, rel); fs.mkdirSync(path.dirname(f), {recursive: true}); fs.writeFileSync(f, text); };
// Every file under dir, with its bytes.
const snap = (dir, rel = '', out = {}) => {
  for (const n of fs.existsSync(dir) ? fs.readdirSync(dir).sort() : []) {
    const f = path.join(dir, n), r = rel + n;
    if (fs.statSync(f).isDirectory()) snap(f, r + '/', out); else out[r] = fs.readFileSync(f).toString('hex');
  }
  return out;
};
const say = (w, prompt) => w.hook('prompt', {prompt}).reason;
const body = (name, text) => '---\nname: ' + name + '\ndescription: About ' + name + '\n---\n' + text + '\n';
const BIN = Buffer.from([0, 255, 13, 10, 0, 7]);
// Three skills bgreview may merge (pr-a, pr-b, pr-wide) and one it may not (mine).
function library(extra) {
  const w = world(extra);
  put(w, 'pr-a/SKILL.md', body('pr-a', 'Rule A, see references/a.md'));
  put(w, 'pr-a/references/a.md', 'depth A\n');
  put(w, 'pr-a/scripts/check.bin', BIN);
  put(w, 'pr-b/SKILL.md', body('pr-b', 'Rule B'));
  put(w, 'pr-wide/SKILL.md', body('pr-wide', 'Rule W'));
  put(w, 'mine/SKILL.md', body('mine', 'Rule M'));
  for (const s of ['pr-a', 'pr-b', 'pr-wide']) assert.match(say(w, '/bgreview:adopt ' + s), /now managed/);
  return w;
}
const merge = (o = {}) => ({into: 'pr', from: ['pr-a', 'pr-b'], reason: 'same class',
  changes: [{kind: 'skill', op: 'create', path: 'pr/SKILL.md', content: body('pr', 'Rule A, B. See references/a.md and run \x60scripts/check.bin\x60.')}],
  files: [{from: 'pr-a/references/a.md', action: 'move', to: 'references/a.md'}, {from: 'pr-a/scripts/check.bin', action: 'move', to: 'scripts/check.bin'}], ...o});
function tidy(w, merges, during) {
  w.answer({summary: 'sum', merges});
  assert.match(say(w, '/bgreview:tidy focus here'), /in the background/);
  if (during) { for (let i = 0; i < 100 && !fs.existsSync(w.p('call.json')); i++) sleep(50); during(); }
  for (let i = 0; i < 150 && !(/cost=/.test(w.log()) && !fs.existsSync(w.p('data', 'locks', 'tidy.lock'))); i++) sleep(100);
  const n = w.hook('prompt', {prompt: 'next'});
  assert(n, w.log());
  return n.systemMessage;
}
// Automatic merging. age: days since the last run; known: skills that run has seen.
const DAY = 86400, clock = () => Math.floor(Date.now() / 1000);
const tidyState = w => JSON.parse(fs.readFileSync(w.p('data', 'tidy.json'), 'utf8'));
const aged = (w, age, known = [], tried = age) => fs.writeFileSync(w.p('data', 'tidy.json'),
  JSON.stringify({at: clock() - age * DAY, tried: clock() - tried * DAY, skills: known}));
const tidyRuns = w => (w.log().match(/ auto tidy model=/g) || []).length;
function settle(w, runs) {
  for (let i = 0; i < 150 && !(tidyRuns(w) >= runs && !fs.existsSync(w.p('data', 'locks', 'tidy.lock'))); i++) sleep(100);
  assert.strictEqual(tidyRuns(w), runs, w.log());
}
// A stop that must not start a run: nothing is left behind by one.
function quiet(w, why) {
  w.hook('stop');
  assert.deepStrictEqual(fs.readdirSync(w.p('data', 'runs')).filter(n => n.startsWith('tidy')), [], why);
}
const idle = w => fs.readFileSync(w.p('data', 'journal.json'), 'utf8') === '';
const lastId = text => text.match(/rollback (\w+)/)[1];

const tests = {
  'the review prompt steers towards broad skills'() {
    const {input} = review([]).call();
    for (const re of [/few broad skills/, /never one file per session/, /suggest \/bgreview:tidy/, /class of task it covers/]) assert.match(input, re);
  },
  'an explicit review with nothing to save still shows its summary'() {
    const w = review([]);
    assert.match(w.hook('prompt', {prompt: 'next'}).systemMessage, /nothing to save: sum/);
  },
  'skills written by a review are managed, others are not'() {
    const w = review([skill()], {BGREVIEW_SKILL_MODE: 'auto'});
    put(w, 'mine/SKILL.md', body('mine', 'x'));
    const text = say(w, '/bgreview:skills');
    assert.match(text, /deploy: managed/); assert.match(text, /mine: yours, left alone/);
    assert.match(w.run(['skills']).stdout, /deploy: managed/);
    assert.match(say(w, '/bgreview:adopt nope'), /Not done/);
    assert.match(say(w, '/bgreview:adopt ../x'), /Not done/);
  },
  'rollback undoes a skill change once, and refuses after a later edit'() {
    const w = review([skill({op: 'replace', content: undefined, old: '1. Build', new: '1. Test'})], {}, w => put(w, 'deploy/SKILL.md', SKILL));
    const id = lastId(say(w, '/bgreview:apply all')), file = path.join(w.skills, 'deploy', 'SKILL.md');
    const changed = fs.readFileSync(file, 'utf8');
    assert.match(changed, /1\. Test/);
    fs.appendFileSync(file, 'mine\n');
    assert.match(say(w, '/bgreview:rollback ' + id), /NOT undone.*changed in the meantime/);
    assert.match(fs.readFileSync(file, 'utf8'), /mine/);
    fs.writeFileSync(file, changed);
    const redo = lastId(say(w, '/bgreview:rollback ' + id));
    assert.strictEqual(fs.readFileSync(file, 'utf8'), SKILL);
    assert.match(say(w, '/bgreview:rollback ' + id), /NOT undone/);
    assert.match(say(w, '/bgreview:rollback ' + redo), /undone/);
    assert.strictEqual(fs.readFileSync(file, 'utf8'), changed);
    assert.match(say(w, '/bgreview:rollback nope'), /No skill change/);
  },
  'rollback of a new skill removes it and its management'() {
    const w = review([skill()], {BGREVIEW_SKILL_MODE: 'auto'});
    say(w, '/bgreview:rollback ' + lastId(w.hook('prompt', {prompt: 'n'}).systemMessage));
    assert.deepStrictEqual(fs.readdirSync(w.skills), []);
    put(w, 'deploy/SKILL.md', SKILL);
    assert.match(say(w, '/bgreview:skills'), /deploy: yours/);
  },
  'in auto mode merges are written directly and can be undone'() {
    const w = library({BGREVIEW_SKILL_MODE: 'auto'}), before = snap(w.skills);
    fs.writeFileSync(w.p('cfg', 'CLAUDE.md'), 'Always use pr-a for reviews');
    const note = tidy(w, [merge(), merge({into: 'mine'})]);
    assert.match(note, /merged: merge pr-a, pr-b -> pr \(undo[^]*still mentions pr-a[^]*refused/);
    assert.deepStrictEqual(fs.readdirSync(w.skills).sort(), ['mine', 'pr', 'pr-wide']);
    assert.match(say(w, '/bgreview:pending'), /Nothing pending/);
    assert.match(say(w, '/bgreview:rollback ' + lastId(note)), /undone/);
    assert.deepStrictEqual(snap(w.skills), before);
  },
  'a path that pointed outside a source skill may stay, an invented one may not'() {
    const lib = () => {
      const w = library({BGREVIEW_SKILL_MODE: 'auto'});
      put(w, 'pr-b/SKILL.md', body('pr-b', 'Rule B, reuse \x60scripts/project-export.py\x60 of the project'));
      return w;
    };
    const to = text => merge({changes: [{kind: 'skill', op: 'create', path: 'pr/SKILL.md', content: body('pr', 'See references/a.md, scripts/check.bin, ' + text)}]});
    assert.match(tidy(lib(), [to('scripts/invented.py')]), /invented.py, which would not exist/);
    assert.match(tidy(lib(), [to('scripts/project-export.py')]), /merged: merge pr-a, pr-b -> pr/);
  },
  'every proposed merge is looked at, and any over the limit are reported'() {
    const w = library({BGREVIEW_SKILL_MODE: 'auto'}), bad = n => Array.from({length: n}, () => merge({into: 'mine'}));
    assert.match(tidy(w, [...bad(12), merge()]), /merged: merge pr-a, pr-b -> pr/);
    assert.match(tidy(library(), bad(42)), /2 more proposed merge/);
  },
  'a merge waits in ask mode, then applies and rolls back exactly'() {
    const w = library(), before = snap(w.skills);
    fs.writeFileSync(w.p('cfg', 'CLAUDE.md'), 'Always use pr-a for reviews');
    const note = tidy(w, [merge()]);
    assert.match(note, /waiting for approval[^]*merge pr-a, pr-b -> pr/);
    assert.deepStrictEqual(snap(w.skills), before);
    const {args, input} = w.call();
    assert(!args.includes('--resume') && args.includes('Read,Grep,Glob') && args.includes('dontAsk'));
    assert.match(input, /focus here/); assert.match(input, /- pr-a: SKILL.md/); assert.doesNotMatch(input, /- mine/);
    assert.match(say(w, '/bgreview:tidy'), /still wait/);
    assert.match(say(w, '/bgreview:pending'), /move pr-a\/scripts\/check.bin[^]*still mentions pr-a: .*CLAUDE.md/);
    const done = say(w, '/bgreview:apply all'), after = snap(w.skills);
    assert.match(done, /applied[^]*still mentions pr-a/);
    assert.deepStrictEqual(Object.keys(after).sort(), ['mine/SKILL.md', 'pr-wide/SKILL.md', 'pr/SKILL.md', 'pr/references/a.md', 'pr/scripts/check.bin']);
    assert.strictEqual(after['pr/scripts/check.bin'], BIN.toString('hex'));
    assert.deepStrictEqual(fs.readdirSync(w.skills).sort(), ['mine', 'pr', 'pr-wide']);
    assert.match(say(w, '/bgreview:skills'), /pr: managed/);
    assert.match(say(w, '/bgreview:rollback ' + lastId(done)), /undone/);
    assert.deepStrictEqual(snap(w.skills), before);
    assert.match(say(w, '/bgreview:skills'), /pr-a: managed/);
  },
  'a merge into an existing skill keeps its other files'() {
    const w = library();
    put(w, 'pr-wide/templates/t.md', 'T\n');
    tidy(w, [merge({into: 'pr-wide', from: ['pr-wide', 'pr-b'], files: [], changes: [{kind: 'skill', op: 'append', path: 'pr-wide/SKILL.md', content: '## B\nRule B'}]})]);
    assert.match(say(w, '/bgreview:apply all'), /applied/);
    assert.match(fs.readFileSync(path.join(w.skills, 'pr-wide', 'SKILL.md'), 'utf8'), /Rule W\n## B\nRule B/);
    assert(fs.existsSync(path.join(w.skills, 'pr-wide', 'templates', 't.md')) && !fs.existsSync(path.join(w.skills, 'pr-b')));
  },
  'bad merges are refused'() {
    const good = merge(), files = good.files, main = c => [{...good.changes[0], content: c}];
    const cases = [
      [{into: '../x'}, /plain skill name/], [{into: 'mine'}, /not managed/], [{from: ['pr-a', 'mine']}, /not managed/],
      [{from: ['pr-a', 'gone']}, /no skill/], [{from: ['pr-a', 'pr-a']}, /twice/], [{from: ['pr-a']}, /at least two/],
      [{into: 'pr-a', from: ['pr-a']}, /at least one/], [{from: ['pr-a', 'pr-wide']}, /pinned/],
      [{files: files.slice(1)}, /does not say what happens to pr-a\/references\/a.md/],
      [{files: [{...files[0], action: 'drop'}, files[1]]}, /no reason/],
      [{files: [{...files[0], action: 'distill', to: 'references/none.md'}, files[1]]}, /does not write/],
      [{files: [{...files[0], to: '../../evil.md'}, files[1]]}, /cannot move/], [{files: [{...files[0], to: 'SKILL.md'}, files[1]]}, /cannot become/],
      [{files: [...files, {from: 'mine/SKILL.md', action: 'drop', reason: 'x'}]}, /not a supporting file/],
      [{files: [files[0], {...files[1], to: 'references/A.md'}]}, process.platform === 'linux' ? /would not exist/ : /already exists/],
      [{changes: []}, /does not write pr\/SKILL.md/], [{changes: main(body('pr', 'see references/lost.md'))}, /references\/lost.md, which would not exist/],
      [{changes: main(body('pr', 'x'.repeat(24001)))}, /limit is 24000/], [{changes: main('no frontmatter')}, /frontmatter/],
      [{changes: main(body('pr', '!\x60calc\x60'))}, /runs by itself/],
      [{changes: [...good.changes, {kind: 'skill', op: 'write', path: 'mine/SKILL.md', content: 'x'}]}, /outside 'pr'/],
    ];
    const bad = i => cases.slice(i, i + 10);
    for (let i = 0; i < cases.length; i += 10) {
      const w = library(); say(w, '/bgreview:pin pr-wide');
      const before = snap(w.skills), lines = tidy(w, bad(i).map(([o]) => merge(o))).split('\n').filter(l => /refused/.test(l));
      assert.strictEqual(lines.length, bad(i).length, lines.join('\n'));
      bad(i).forEach(([, re], k) => assert.match(lines[k], re));
      assert.deepStrictEqual(snap(w.skills), before);
      assert.match(say(w, '/bgreview:pending'), /Nothing pending/);
    }
  },
  'edits during or after the proposal stop the merge'() {
    let w = library({FAKE_DELAY: '1000'});
    assert.match(tidy(w, [merge()], () => fs.appendFileSync(path.join(w.skills, 'pr-b', 'SKILL.md'), 'new rule\n')), /'pr-b' changed since/);
    w = library(); tidy(w, [merge()]);
    put(w, 'pr-a/references/late.md', 'late');
    const before = snap(w.skills);
    assert.match(say(w, '/bgreview:apply all'), /NOT applied, 'pr-a' changed since/);
    assert.deepStrictEqual(snap(w.skills), before);
  },
  'skills with commands or invocation settings, and links, stay out of merges'() {
    const w = library();
    put(w, 'pr-b/SKILL.md', body('pr-b', 'x').replace('name:', 'disable-model-invocation: true\nname:'));
    put(w, 'pr-wide/SKILL.md', body('pr-wide', '!\x60date\x60'));
    assert.match(say(w, '/bgreview:tidy'), /Nothing to merge: 1 skill/);
    fs.mkdirSync(w.p('outside')); fs.symlinkSync(w.p('outside'), path.join(w.skills, 'pr-a', 'assets'), 'junction');
    assert.match(say(w, '/bgreview:tidy'), /Nothing to merge: 0 skill/);
  },
  'a merge that fails half way restores everything'() {
    const w = library(); tidy(w, [merge()]);
    const before = snap(w.skills), dir = path.join(w.skills, 'pr-b'), locked = process.platform === 'win32' ? path.join(dir, 'SKILL.md') : dir;
    fs.chmodSync(locked, process.platform === 'win32' ? 0o444 : 0o555); // cannot be removed
    const text = say(w, '/bgreview:apply all');
    fs.chmodSync(locked, 0o755);
    assert.match(text, /NOT applied, cannot remove/);
    assert.deepStrictEqual(snap(w.skills), before);
    assert(!fs.existsSync(path.join(w.skills, 'pr')) && idle(w));
    assert.match(say(w, '/bgreview:apply all'), /: applied/); // still pending, works now
  },
  'a merge cut off by a crash is undone at the next hook'() {
    const w = library(); tidy(w, [merge()]);
    const before = snap(w.skills), ledger = w.p('data', 'ledger.jsonl');
    fs.writeFileSync(w.p('data', 'journal.json'), '{"id": "to'); // torn: nothing had been written yet
    assert.match(say(w, '/bgreview:apply all'), /: applied/);
    // As if the program died after some of its writes: the journal exists, the ledger line does not.
    const lines = fs.readFileSync(ledger, 'utf8').trimEnd().split('\n');
    fs.writeFileSync(w.p('data', 'journal.json'), lines.pop());
    fs.writeFileSync(ledger, lines.join('\n') + '\n');
    put(w, 'pr-b/SKILL.md', Buffer.from(before['pr-b/SKILL.md'], 'hex'));
    w.hook('start');
    assert.deepStrictEqual(snap(w.skills), before);
    assert(idle(w));
  },
  'a file held by another program is waited for, and nothing is lost when it stays held'() {
    if (process.platform !== 'win32') return; // elsewhere an open file can be replaced
    const change = skill({op: 'replace', content: undefined, old: '1. Build', new: '1. Test'});
    for (const [ms, saved] of [[1200, true], [9000, false]]) {
      const w = world({BGREVIEW_SKILL_MODE: 'auto'}), file = path.join(w.skills, 'deploy', 'SKILL.md'), held = w.p('held');
      put(w, 'deploy/SKILL.md', SKILL);
      const q = s => "'" + s.replace(/'/g, "''") + "'";
      const ps = spawn('powershell', ['-NoProfile', '-Command', '$f = [IO.File]::Open(' + q(file) + ", 'Open', 'Read', 'Read'); Set-Content -LiteralPath " + q(held) +
        ' x; Start-Sleep -Milliseconds ' + ms + '; $f.Close()'], {stdio: 'ignore'});
      for (let i = 0; i < 200 && !fs.existsSync(held); i++) sleep(50);
      w.answer({summary: 'sum', changes: [change]});
      w.hook('prompt', {prompt: '/bgreview:refine'}); w.hook('stop'); w.wait();
      const text = w.hook('prompt', {prompt: 'n'}).systemMessage;
      ps.kill();
      assert.match(text, saved ? /saved: skill/ : /waiting for approval.*could not be written now/);
      if (!saved) { sleep(300); assert.match(say(w, '/bgreview:apply all'), /: applied/); }
      assert.match(fs.readFileSync(file, 'utf8'), /1\. Test/);
    }
  },
  'many changes in a row are all written, also when a watcher keeps files open'() {
    // Opens every file it sees under the data directory and keeps it for a while, as seen under ~/.claude/plugins.
    const w = review([skill(), ...[...Array(8)].map((_, i) => skill({path: 'deploy/references/r' + i + '.md', content: 'r' + i}))], {BGREVIEW_SKILL_MODE: 'auto'}, w => {
      const code = 'const fs=require("fs"),d=process.argv[1],seen=new Set();setInterval(()=>{for(const n of ["journal.json","locks/library.lock","ledger.jsonl"])try{const f=fs.openSync(d+"/"+n,"r");setTimeout(()=>fs.closeSync(f),700)}catch{}},5);setTimeout(()=>process.exit(),6000)';
      w.watcher = spawn(process.execPath, ['-e', code, w.p('data')], {stdio: 'ignore'});
      sleep(300);
    });
    w.watcher.kill();
    assert.doesNotMatch(w.log(), /refused|queued/);
    assert.strictEqual(fs.readdirSync(path.join(w.skills, 'deploy', 'references')).length, 8);
  },
  'merging starts by itself after enough days and enough new skills, not before'() {
    const w = library({BGREVIEW_SKILL_MODE: 'auto'}), before = snap(w.skills);
    w.answer({summary: 'sum', merges: [merge()]});
    quiet(w, 'the first stop only notes what is there');
    assert.deepStrictEqual(tidyState(w).skills, ['pr-a', 'pr-b', 'pr-wide']); // not mine
    aged(w, 6.9); quiet(w, 'too early');
    aged(w, 8, ['pr-a']); quiet(w, 'two new skills, three needed');
    assert.match(say(w, '/bgreview:status'), /merging: every 7 day\(s\), once 3 skills are new \(2 now, counting since/);
    assert.deepStrictEqual(snap(w.skills), before);
    aged(w, 7.1);
    const t = Date.now(); w.hook('stop'); assert(Date.now() - t < 1000, 'the hook must not wait');
    settle(w, 1);
    assert.deepStrictEqual(fs.readdirSync(w.skills).sort(), ['mine', 'pr', 'pr-wide']);
    assert(clock() - tidyState(w).at < 60);
    // The user may never come back to the session that started it: the next one gets the report, once.
    const other = {session_id: 'bbbbbbbb-0000-0000-0000-000000000001', prompt: 'hi'};
    const text = w.hook('prompt', other).systemMessage;
    assert.match(text, /merged: merge pr-a, pr-b -> pr/);
    assert.strictEqual(w.hook('prompt', {prompt: 'next'}), null);
    // Neither the merged skill nor the ones brought back count as new.
    say(w, '/bgreview:rollback ' + lastId(text));
    assert.deepStrictEqual(snap(w.skills), before);
    aged(w, 8, tidyState(w).skills); w.env.BGREVIEW_TIDY_MIN_NEW = '1'; quiet(w, 'nothing new');
    put(w, 'pr-c/SKILL.md', body('pr-c', 'Rule C')); quiet(w, 'not managed');
    say(w, '/bgreview:adopt pr-c'); w.answer({summary: 'sum', merges: []}); w.hook('stop'); settle(w, 2);
    assert.strictEqual(w.hook('prompt', {prompt: 'next'}), null); // nothing merged, nothing to say
  },
  'automatic merging waits for approval in ask mode, and does not pile up proposals'() {
    const w = library(), before = snap(w.skills);
    w.answer({summary: 'sum', merges: [merge()]});
    aged(w, 8); w.hook('stop'); settle(w, 1);
    assert.match(w.hook('start').systemMessage, /waiting for approval/);
    assert.deepStrictEqual(snap(w.skills), before);
    aged(w, 8); quiet(w, 'a proposal is still waiting');
    say(w, '/bgreview:reject all'); w.hook('stop'); settle(w, 2);
  },
  'automatic merging can be turned off, and a run asked for restarts the clock'() {
    for (const extra of [{BGREVIEW_TIDY_DAYS: '0'}, {BGREVIEW_ENABLED: 'false'}, {BGREVIEW_SKILL_MODE: 'off'}, {CLAUDE_CODE_ENTRYPOINT: 'sdk-cli'}]) {
      const w = library(); aged(w, 99); Object.assign(w.env, extra); quiet(w, JSON.stringify(extra));
    }
    const w = library(); aged(w, 99); tidy(w, []); quiet(w, 'just done by hand');
    assert.strictEqual(tidyRuns(w), 0);
  },
  'a failed automatic run is reported and tried again after a day'() {
    const w = library();
    w.answer('no json'); aged(w, 8); w.hook('stop'); settle(w, 1);
    assert.match(w.hook('prompt', {prompt: 'next'}).systemMessage, /Skill merge: .*no change list.*Nothing was changed/);
    const s = tidyState(w);
    assert(clock() - s.at > 7 * DAY && clock() - s.tried < 60, JSON.stringify(s));
    w.hook('stop'); sleep(500); assert.strictEqual(tidyRuns(w), 1);
    aged(w, 9, [], 1.1); w.hook('stop'); settle(w, 2);
  },
  'sessions that find a merge due at the same time start one run'() {
    const w = library({FAKE_DELAY: '500'});
    w.answer({summary: 'sum', merges: []}); aged(w, 8);
    for (const n of [1, 2, 3]) w.hook('stop', {session_id: 'cccccccc-0000-0000-0000-00000000000' + n});
    settle(w, 1); sleep(1500);
    assert.strictEqual(tidyRuns(w), 1);
    assert.deepStrictEqual(fs.readdirSync(w.p('data', 'runs')), []);
  },
  'a failed merge run says so and changes nothing'() {
    const w = library(), before = snap(w.skills);
    w.answer('no json'); say(w, '/bgreview:tidy');
    for (let i = 0; i < 100 && !(/cost=/.test(w.log()) && !fs.existsSync(w.p('data', 'locks', 'tidy.lock'))); i++) sleep(100);
    assert.match(w.hook('start').systemMessage, /no change list. Nothing was changed/);
    assert.deepStrictEqual(snap(w.skills), before);
  },
  'memory review fires on the 10th user turn, not before'() {
    const w = world();
    for (let i = 1; i <= 9; i++) { w.hook('prompt', {prompt: 'q'}); w.user('q'); w.hook('stop'); }
    assert(!w.started());
    w.hook('prompt', {prompt: 'q'}); w.hook('stop'); w.wait();
    assert.match(w.call().input, /## Memory/);
    assert.doesNotMatch(w.call().input, /## Skills/);
    assert.strictEqual(w.state().turns, 0);
  },
  'skill review counts model responses with tools, not records'() {
    const w = world();
    w.hook('prompt', {prompt: 'q'});
    for (let i = 0; i < 9; i++) w.tool();
    w.hook('stop');
    assert(!w.started());
    assert.strictEqual(w.state().iters, 9);
    w.tool(); w.hook('stop'); w.wait();
    assert.match(w.call().input, /## Skills/);
    assert.doesNotMatch(w.call().input, /## Memory/);
  },
  'a partial last transcript line is counted once it is complete'() {
    const w = world(), line = JSON.stringify({type: 'assistant', message: {id: 'm', content: [{type: 'tool_use', name: 'Bash', input: {}}]}});
    fs.appendFileSync(w.transcript, line.slice(0, 40)); w.hook('stop');
    assert.strictEqual(w.state().iters, 0);
    fs.appendFileSync(w.transcript, line.slice(40) + '\n'); w.hook('stop');
    assert.strictEqual(w.state().iters, 1);
  },
  'direct writes to memory or skills reset their counters'() {
    const w = world();
    for (let i = 0; i < 5; i++) w.hook('prompt', {prompt: 'q'});
    w.tool(); w.tool();
    w.tool('Write', {file_path: path.join(w.memory, 'a.md')}); w.hook('stop');
    assert.deepStrictEqual([w.state().turns, w.state().iters], [0, 3]);
    w.tool('Edit', {file_path: path.join(w.skills, 'x', 'SKILL.md')}); w.hook('stop');
    assert.strictEqual(w.state().iters, 0);
  },
  'no review inside a review, a subagent, a scripted run, or when disabled'() {
    for (const [extra, more] of [[{BGREVIEW_CHILD: '1'}], [{}, {agent_id: 'x'}], [{CLAUDE_CODE_ENTRYPOINT: 'sdk-cli'}], [{CLAUDE_PLUGIN_OPTION_ENABLED: 'false'}]]) {
      const w = world(extra);
      for (let i = 0; i < 12; i++) { w.hook('prompt', {prompt: 'q', ...more}); w.tool(); }
      w.hook('stop', more);
      assert(!fs.existsSync(w.p('data', 'runs')) || !w.started());
    }
  },
  'same model forks the session read-only; refine passes the focus'() {
    const {args, input, child, settings} = review([]).call();
    assert(args.includes('--fork-session') && args.includes('--no-session-persistence') && args.includes('dontAsk'));
    assert.strictEqual(args[args.indexOf('--model') + 1], 'claude-main');
    assert(!args.some(a => /allowedTools|dangerously|bypass|acceptEdits/i.test(a)));
    assert.strictEqual(child, '1');
    assert.match(input, /look at "tabs"/);
    assert(settings.permissions.allow.every(r => /^Read\(\/\//.test(r)));
    assert.strictEqual(settings.hooks.PreToolUse[0].hooks[0].onFailure, 'block');
  },
  'the reviewer is told when the conversation took place'() {
    const at = (w, day, text) => w.rec({type: 'user', timestamp: day + 'T10:00:00.000Z', message: {role: 'user', content: text}});
    const prep = w => { at(w, '2020-01-02', 'one'); at(w, '2020-01-02', 'two'); at(w, '2020-03-04', 'three'); };
    const today = new Date().toISOString().slice(0, 10);
    for (const model of ['', 'other']) {
      const {input} = review([], {BGREVIEW_MODEL: model}, prep).call();
      assert(input.includes('ran from 2020-01-02 to 2020-03-04 (UTC). Today is ' + today), input);
      assert.match(input, /\.git\/logs\/HEAD/);
      if (model) assert.strictEqual(input.match(/^DATE: /gm).length, 2); // once per day, not per message
    }
    assert(!review([]).call().input.includes('## Dates')); // nothing dated: say nothing
  },
  'another model gets a digest'() {
    const w = review([], {BGREVIEW_MODEL: 'other'}, w => { w.user('EARLY ' + 'x'.repeat(1000)); for (let i = 0; i < 20; i++) w.tool(); });
    const {args, input} = w.call();
    assert(!args.includes('--resume') && args.includes('--tools'));
    assert.match(input, /EARLY x{294}\n/);
    assert.match(input, /TOOL RESULT: result 21/);
    assert.doesNotMatch(input, /TOOL RESULT: result 2\n/);
  },
  'a fork over the budget is done again from a condensed conversation'() {
    const over = w => w.rec({type: 'cost-state', totalCostUSD: 6.23});
    const w = review([mem()], {FAKE_OVER: '7.35'}, over);
    for (let i = 0; i < 100 && !/cost=[^]*cost=/.test(w.log()); i++) sleep(100);
    const lines = w.log().trim().split('\n').filter(l => /cost=/.test(l));
    assert.strictEqual(lines.length, 2, w.log());
    assert.match(lines[0], / fork .*cost=\$1\.1200 .*over the budget/); // without what the session had cost before
    assert.match(lines[1], / digest .*cost=\$0\.0100 .*1 change/);
    const {args, input} = w.call();
    assert(!args.includes('--resume') && args[args.indexOf('--model') + 1] === 'claude-main', String(args));
    assert.match(input, /<conversation>[^]*Background review/i);
    assert(fs.existsSync(path.join(w.memory, 'likes-tabs.md')));
    // The next review of this session does not try the fork again.
    fs.rmSync(w.p('call.json.fork'));
    w.hook('prompt', {prompt: '/bgreview:refine'}); w.user('more'); w.tool(); w.answer({summary: 's', changes: []});
    w.hook('stop');
    for (let i = 0; i < 100 && !/(cost=[^]*){3}/.test(w.log()); i++) sleep(100);
    assert.match(w.log().trim().split('\n').pop(), / digest /);
    assert(!fs.existsSync(w.p('call.json.fork')));
  },
  'a fork is logged without the cost the session brought along'() {
    const w = review([], {}, w => w.rec({type: 'cost-state', totalCostUSD: 0.004}));
    assert.match(w.log(), / fork .*cost=\$0\.0060 /);
    assert(!fs.existsSync(w.p('data', 'state', w.sid + '.condensed')));
  },
  'the guard denies every tool but reads'() {
    const w = world(), g = t => w.run(['guard'], typeof t === 'string' ? t : JSON.stringify(t));
    for (const t of ['Read', 'Grep', 'Glob']) { const r = g({tool_name: t}); assert.strictEqual(r.status, 0); assert.strictEqual(r.stdout, ''); }
    for (const t of ['Write', 'Edit', 'Bash', 'PowerShell', 'Agent', 'Skill', 'mcp__x__y']) assert.strictEqual(g({tool_name: t}).status, 2);
    assert.strictEqual(g('not json').status, 2);
  },
  'memory is saved directly, skills wait for the user'() {
    const w = review([mem(), {kind: 'memory', op: 'append', path: 'MEMORY.md', content: '- [Tabs](likes-tabs.md)', reason: 'r'}, skill()]);
    assert.strictEqual(fs.readFileSync(path.join(w.memory, 'likes-tabs.md'), 'utf8'), 'tabs 中文\n');
    assert.match(fs.readFileSync(path.join(w.memory, 'MEMORY.md'), 'utf8'), /Tabs/);
    assert(!fs.existsSync(path.join(w.skills, 'deploy')));
    const n = w.hook('prompt', {prompt: 'next'});
    assert.match(n.systemMessage, /saved: memory likes-tabs.md[^]*waiting for approval/);
    assert.strictEqual(w.hook('prompt', {prompt: 'next'}), null); // shown once
    assert.match(w.hook('prompt', {prompt: '/bgreview:pending'}).reason, /deploy\/SKILL.md[^]*1\. Build/);
    assert.match(w.hook('prompt', {prompt: '/bgreview:apply all'}).reason, /applied/);
    assert.strictEqual(fs.readFileSync(path.join(w.skills, 'deploy', 'SKILL.md'), 'utf8'), SKILL);
    assert.match(w.hook('prompt', {prompt: '/bgreview:pending'}).reason, /Nothing pending/);
  },
  'reject drops a change; the terminal cannot approve'() {
    const w = review([skill()]);
    assert.strictEqual(w.run(['apply', 'all']).status, 64);
    assert.match(w.hook('prompt', {prompt: '/bgreview:reject all'}).reason, /rejected/);
    assert(!fs.existsSync(path.join(w.skills, 'deploy')));
  },
  'queued memory goes to its own project, whoever approves'() {
    const w = review([mem()], {BGREVIEW_MEMORY_MODE: 'ask'});
    w.env.BGREVIEW_MEMORY_DIR = w.p('elsewhere');
    w.hook('prompt', {prompt: '/bgreview:apply all'});
    assert(fs.existsSync(path.join(w.memory, 'likes-tabs.md')));
  },
  'skill auto mode writes, patches CRLF files, and keeps a backup'() {
    const w = review([skill({op: 'replace', content: undefined, old: '1. Build\n2. Ship', new: '1. Test\n2. Ship'})], {BGREVIEW_SKILL_MODE: 'auto'}, w => {
      fs.mkdirSync(path.join(w.skills, 'deploy'), {recursive: true});
      fs.writeFileSync(path.join(w.skills, 'deploy', 'SKILL.md'), (SKILL + '2. Ship\n').replace(/\n/g, '\r\n'));
    });
    assert.strictEqual(fs.readFileSync(path.join(w.skills, 'deploy', 'SKILL.md'), 'utf8'), (SKILL + '2. Ship\n').replace('Build', 'Test').replace(/\n/g, '\r\n'));
    assert.match(fs.readFileSync(w.p('data', 'archive', only(w.p('data', 'archive')), 'deploy', 'SKILL.md'), 'utf8'), /Build/);
  },
  'unsafe or malformed changes are refused'() {
    const outside = [];
    const w = review([
      mem({path: '../evil.md'}), mem({path: 'C:/evil.md'}), mem({path: 'a.md:ads.md'}), mem({path: '..\\evil.md'}), mem({path: 'x.exe'}), mem({path: 'sub/x.md'}),
      skill({path: 'synced/SKILL.md'}), skill({path: 'deploy/../../x/SKILL.md'}), skill({path: 'deploy/run.sh'}), skill({path: 'linked/SKILL.md'}),
      skill({path: 'a/SKILL.md', content: SKILL + '!`calc`\n'}), skill({path: 'b/SKILL.md', content: SKILL.replace('name:', 'hooks:\n  Stop: x\nname:')}),
      skill({path: 'c/SKILL.md', content: SKILL.replace('name:', '"allowed-tools" : Bash\nname:')}), skill({path: 'd/SKILL.md', content: 'no frontmatter'}),
      {kind: 'settings', op: 'create', path: 'x.md', content: 'x'}, mem({op: 'replace', path: 'dup.md', old: 'a', new: 'b'}), mem({path: 'dup.md'}),
    ], {BGREVIEW_SKILL_MODE: 'auto'}, w => {
      fs.mkdirSync(w.memory, {recursive: true}); fs.writeFileSync(path.join(w.memory, 'dup.md'), 'a a');
      fs.mkdirSync(w.skills, {recursive: true}); fs.mkdirSync(w.p('outside')); outside.push(w.p('outside'));
      fs.symlinkSync(w.p('outside'), path.join(w.skills, 'linked'), 'junction');
    });
    assert.strictEqual((w.log().match(/refused/g) || []).length, 17, w.log());
    assert.deepStrictEqual(fs.readdirSync(w.memory), ['dup.md']);
    assert.deepStrictEqual(fs.readdirSync(w.skills), ['linked']);
    assert.deepStrictEqual(fs.readdirSync(outside[0]), []);
  },
  'failures are reported and one review runs at a time'() {
    const w = world({FAKE_DELAY: '1500'});
    w.answer('no json here');
    w.hook('prompt', {prompt: '/bgreview:refine'}); const t = Date.now(); w.hook('stop');
    assert(Date.now() - t < 1000, 'the hook must not wait for the review');
    for (let i = 0; i < 50 && !fs.existsSync(w.p('call.json')); i++) sleep(50);
    w.hook('prompt', {prompt: '/bgreview:refine again'}); w.hook('stop');
    assert.strictEqual(w.state().refine, true); // still due
    w.wait();
    assert.match(w.hook('start').systemMessage, /no change list/);
  },
  'preempt cancels, a timeout stops the reviewer'() {
    let w = world({FAKE_DELAY: '20000', BGREVIEW_PREEMPT: '1'});
    w.hook('prompt', {prompt: '/bgreview:refine'}); w.hook('stop');
    for (let i = 0; i < 50 && !fs.existsSync(w.p('call.json')); i++) sleep(50);
    w.hook('prompt', {prompt: 'next'}); w.wait();
    assert.match(w.log(), /cancelled/);
    w = world({FAKE_DELAY: '20000', BGREVIEW_TIMEOUT: '1'});
    w.hook('prompt', {prompt: '/bgreview:refine'}); w.hook('stop'); w.wait();
    assert.match(w.log(), /timed out/);
  },
  'worktrees share the main checkout\'s memory directory'() {
    const w = world();
    fs.mkdirSync(w.p('main', '.git', 'worktrees', 'wt'), {recursive: true}); fs.mkdirSync(w.p('wt'));
    fs.writeFileSync(w.p('wt', '.git'), 'gitdir: ' + w.p('main', '.git', 'worktrees', 'wt').replace(/\\/g, '/') + '\n');
    w.env.CLAUDE_PROJECT_DIR = w.p('wt');
    w.hook('prompt', {prompt: '/bgreview:refine'}); w.answer({summary: 's', changes: [mem()]}); w.hook('stop'); w.wait();
    assert(fs.existsSync(path.join(w.p('cfg', 'projects'), w.p('main').replace(/[^a-zA-Z0-9]/g, '-'), 'memory', 'likes-tabs.md')), w.log());
  },
};
let bad = 0;
const [part, parts] = (process.argv[2] || '1/1').split('/').map(Number);
assert(part >= 1 && part <= parts, 'usage: node tests/run.js [part/parts]');
for (const [name, fn] of Object.entries(tests).filter((_, i) => i % parts === part - 1)) {
  try { fn(); console.log('ok   ' + name); } catch (e) { bad++; console.log('FAIL ' + name + '\n     ' + String(e.stack).split('\n').slice(0, 6).join('\n     ')); }
}
fs.rmSync(top, {recursive: true, force: true, maxRetries: 10, retryDelay: 200});
console.log(bad ? bad + ' failed' : 'all passed');
process.exit(bad ? 1 : 0);
