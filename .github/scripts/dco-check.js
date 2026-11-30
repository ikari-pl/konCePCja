// DCO sign-off check for pull requests (see CONTRIBUTING.md, "Inbound
// license grant"). Run by .github/workflows/dco.yml through
// actions/github-script; `node .github/scripts/dco-check.js <pr>` runs the
// same decision locally against a real PR (read-only, needs `gh` auth).
//
// A PR passes when one of these holds:
//   - every commit has a "Signed-off-by: Name <email>" line, except merge
//     commits, bot commits and the repository owner's own commits (the
//     licensor needs no grant). The owner is exempt per COMMIT, not per PR:
//     an owner's PR that carries someone else's commits still needs their
//     sign-off;
//   - the PR author has commented the consent sentence below.

const MARKER = '<!-- dco-check -->';
const CONSENT = 'I agree to the inbound license grant in CONTRIBUTING.md';
const SIGNOFF = /^Signed-off-by: .+ <[^>]+>\s*$/m;

function isBot(c) {
  const login = (c.author && c.author.login) || '';
  return login.endsWith('[bot]') || (c.author && c.author.type === 'Bot');
}

// Pure decision: no I/O, so it can be checked locally.
function decide({ prAuthor, owner, commits, comments }) {
  const theirs = commits.filter(
    (c) => c.parents.length < 2 && !isBot(c) && !(c.author && c.author.login === owner));
  if (theirs.length === 0) return { ok: true, reason: 'owner', unsigned: [] };
  const consented = comments.some(
    (c) => c.user && c.user.login === prAuthor && c.body &&
      c.body.toLowerCase().includes(CONSENT.toLowerCase()));
  const unsigned = theirs.filter((c) => !SIGNOFF.test(c.commit.message));
  if (unsigned.length === 0) return { ok: true, reason: 'signed', unsigned };
  if (consented) return { ok: true, reason: 'consent', unsigned };
  return { ok: false, reason: 'unsigned', unsigned };
}

function failBody(unsigned, repoUrl = 'https://github.com/ikari-pl/konCePCja') {
  const list = unsigned.slice(0, 50).map((c) =>
    `- \`${c.sha.slice(0, 8)}\` ${c.commit.message.split('\n')[0].replace(/[<>]/g, '')}`).join('\n');
  const more = unsigned.length > 50 ? `\n- …and ${unsigned.length - 50} more` : '';
  return `${MARKER}
## Legalese, sorry

Thank you for the pull request! Before it can be merged there is one bit of
paperwork. konCePCja is not under an open-source license; it uses its own
[konCePCja Source License](${repoUrl}/blob/HEAD/LICENSE.md). So the project needs
your permission to include your change, and the way you give it is a
\`Signed-off-by\` line on each commit. Your sign-off means you agree to the
[inbound license grant](${repoUrl}/blob/HEAD/CONTRIBUTING.md#inbound-license-grant):
you keep the copyright to your work, and the project may use, change and
distribute it.

These commits have no sign-off:

${list}${more}

**Either of these fixes it:**

1. Sign off the commits and force-push:
   \`\`\`
   git rebase --signoff master
   git push --force-with-lease
   \`\`\`
   For future commits, \`git commit -s\` adds the line for you.
2. Or comment on this pull request with exactly:
   > ${CONSENT}

   That covers every commit in this pull request.

This check runs again on every push and on your comment. Thanks for bearing
with the legalese.`;
}

function passBody(reason) {
  const how = reason === 'consent' ? 'Your consent comment covers the commits' : 'Every commit is signed off';
  return `${MARKER}
## Legalese, sorted

${how}. Thank you!`;
}

async function run({ github, context, core }) {
  const pr = context.payload.pull_request ||
    (await github.rest.pulls.get({ ...context.repo, pull_number: context.payload.issue.number })).data;
  const commits = await github.paginate(github.rest.pulls.listCommits,
    { ...context.repo, pull_number: pr.number, per_page: 100 });
  const comments = await github.paginate(github.rest.issues.listComments,
    { ...context.repo, issue_number: pr.number, per_page: 100 });
  const d = decide({ prAuthor: pr.user.login, owner: context.repo.owner, commits, comments });
  core.info(`DCO: ${d.reason}; ${d.unsigned.length} unsigned of ${commits.length} commits`);
  if (d.reason === 'owner') {
    await github.rest.repos.createCommitStatus({ ...context.repo, sha: pr.head.sha,
      context: 'DCO', state: 'success', description: "All commits are the repository owner's" });
    return;
  }
  const mine = comments.find((c) => c.body && c.body.startsWith(MARKER));
  const body = d.ok ? passBody(d.reason) : failBody(d.unsigned, `https://github.com/${context.repo.owner}/${context.repo.repo}`);
  if (mine) {
    if (mine.body !== body)
      await github.rest.issues.updateComment({ ...context.repo, comment_id: mine.id, body });
  } else if (!d.ok) {
    await github.rest.issues.createComment({ ...context.repo, issue_number: pr.number, body });
  }
  // The result is a commit status on the PR head, not this job's outcome: a
  // run started by a comment is not attached to the PR's commit, so only a
  // status lets the consent comment turn the PR green. Require "DCO".
  await github.rest.repos.createCommitStatus({
    ...context.repo, sha: pr.head.sha, context: 'DCO',
    state: d.ok ? 'success' : 'failure',
    description: d.ok ? (d.reason === 'consent' ? 'Consent comment on file' : 'All commits signed off')
                      : `${d.unsigned.length} commit(s) without Signed-off-by`,
  });
}

module.exports = { run, decide, failBody, passBody, CONSENT };

if (require.main === module) {
  const { execFileSync } = require('child_process');
  const pr = process.argv[2];
  const repo = process.argv[3] || 'ikari-pl/konCePCja';
  const gh = (p) => JSON.parse(execFileSync('gh', ['api', '--paginate', '--slurp', p]).toString()).flat();
  const info = JSON.parse(execFileSync('gh', ['api', `repos/${repo}/pulls/${pr}`]).toString());
  const d = decide({
    prAuthor: info.user.login, owner: repo.split('/')[0],
    commits: gh(`repos/${repo}/pulls/${pr}/commits?per_page=100`),
    comments: gh(`repos/${repo}/issues/${pr}/comments?per_page=100`),
  });
  console.log(`#${pr} by ${info.user.login} (${info.author_association}): ok=${d.ok} reason=${d.reason} unsigned=${d.unsigned.length}`);
}
