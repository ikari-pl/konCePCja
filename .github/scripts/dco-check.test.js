// node .github/scripts/dco-check.test.js
// Runs dco-check.js against a fake GitHub API; no network. Part of
// `make e2e_test` (test/integrated/release_scripts/test.sh).

const assert = require('assert');
const { run, CONSENT } = require('./dco-check.js');

const commit = (login, message) =>
  ({ sha: 'c1', parents: [{}], author: { login, type: 'User' }, commit: { message, author: {} } });

// One PR: calls run() as often as asked and keeps what it posted.
function fakePr({ commits, comments = [], statuses = [] }) {
  const rest = {
    pulls: { listCommits: 'commits', get: async () => ({ data: { number: 7, head: { sha: 'c1' } } }) },
    issues: {
      listComments: 'comments',
      createComment: async ({ body }) => {
        comments.push({ id: comments.length + 1, body, user: { login: 'github-actions[bot]' } });
      },
      updateComment: async ({ comment_id, body }) => {
        comments.find((c) => c.id === comment_id).body = body;
      },
    },
    repos: {
      // As the API does: the newest status of each context.
      getCombinedStatusForRef: async () => {
        const latest = new Map(statuses.map((s) => [s.context, s]));
        return { data: { statuses: [...latest.values()] } };
      },
      createCommitStatus: async ({ context, state, description }) => {
        statuses.push({ context, state, description });
      },
    },
  };
  const github = { rest, paginate: async (what) => (what === 'commits' ? commits : comments) };
  const context = { repo: { owner: 'owner', repo: 'r' }, payload: { issue: { number: 7 } } };
  return { comments, statuses, check: () => run({ github, context, core: { info() {} } }) };
}

(async () => {
  // The same verdict twice is one status.
  for (const commits of [[commit('owner', 'x')], [commit('ann', 'x\n\nSigned-off-by: Ann <a@b.c>')],
                         [commit('ann', 'x')]]) {
    const pr = fakePr({ commits });
    await pr.check();
    await pr.check();
    assert.strictEqual(pr.statuses.length, 1);
  }

  // Another integration's status does not count as ours.
  const other = fakePr({ commits: [commit('owner', 'x')],
    statuses: [{ context: 'codecov/patch', state: 'success', description: '' }] });
  await other.check();
  assert.deepStrictEqual(other.statuses.map((s) => s.context), ['codecov/patch', 'DCO']);

  // A consent comment turns the red status green.
  const pr = fakePr({ commits: [commit('ann', 'x')] });
  await pr.check();
  pr.comments.push({ id: 99, body: CONSENT, user: { login: 'ann' } });
  await pr.check();
  assert.deepStrictEqual(pr.statuses.map((s) => s.state), ['failure', 'success']);

  console.log('dco-check: ok');
})().catch((e) => { console.error(e); process.exit(1); });
