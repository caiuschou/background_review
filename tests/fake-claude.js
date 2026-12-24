// Stands in for `claude -p`: records its arguments and prompt, then answers from FAKE_ANSWER.
const fs = require('fs');
const input = fs.readFileSync(0, 'utf8');
fs.writeFileSync(process.env.FAKE_LOG, JSON.stringify({args: process.argv.slice(2), input, child: process.env.BGREVIEW_CHILD,
  settings: JSON.parse(fs.readFileSync(process.argv[process.argv.indexOf('--settings') + 1], 'utf8'))}));
// FAKE_OVER: a fork runs out of budget at this reported total.
if (process.env.FAKE_OVER && process.argv.includes('--resume')) {
  fs.renameSync(process.env.FAKE_LOG, process.env.FAKE_LOG + '.fork');
  console.log(JSON.stringify({type: 'result', subtype: 'error_max_budget_usd', is_error: true, num_turns: 3, total_cost_usd: Number(process.env.FAKE_OVER), usage: {}}));
  process.exit(1);
}
setTimeout(() => console.log(JSON.stringify({type: 'result', subtype: 'success', is_error: false, num_turns: 2,
  result: fs.readFileSync(process.env.FAKE_ANSWER, 'utf8'), total_cost_usd: 0.01, usage: {input_tokens: 1}})),
  Number(process.env.FAKE_DELAY || 0));
