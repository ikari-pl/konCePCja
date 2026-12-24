// DCO sign-off check for pull requests (see CONTRIBUTING.md, "Inbound
// license grant"). Run by .github/workflows/dco.yml through
// actions/github-script; `node .github/scripts/dco-check.js <pr>` runs the
// same decision locally against a real PR (read-only, needs `gh` auth).
//
// A PR passes when every contributor in it has signed off at least once:
// one commit with a "Signed-off-by: Name <email>" line per author is enough
// (the sign-off is a license grant for their contribution, not a per-commit
// formality). Not counted: merge commits, bot commits and the repository
// owner's own commits (the licensor needs no grant). The owner is exempt per
// COMMIT, not per PR: an owner's PR carrying someone else's commits still
// needs that person's sign-off. A contributor can also sign off by
// commenting the consent sentence below.

const MARKER = '<!-- dco-check -->';
const CONSENT = 'I agree to the inbound license grant in CONTRIBUTING.md';
const SIGNOFF = /^Signed-off-by: .+ <[^>]+>\s*$/m;

function isBot(c) {
  const login = (c.author && c.author.login) || '';
  return login.endsWith('[bot]') || (c.author && c.author.type === 'Bot');
}

function authorKey(c) {
  return (c.author && c.author.login) || (c.commit.author && c.commit.author.email) || 'unknown';
}

// Pure decision: no I/O, so it can be checked locally. `unsigned` lists one
// commit per contributor who has not signed off anywhere in the PR.
function decide({ owner, commits, comments }) {
  const theirs = commits.filter(
    (c) => c.parents.length < 2 && !isBot(c) && !(c.author && c.author.login === owner));
  if (theirs.length === 0) return { ok: true, reason: 'owner', unsigned: [] };
  const consenters = new Set(comments
    .filter((c) => c.user && c.body && c.body.toLowerCase().includes(CONSENT.toLowerCase()))
    .map((c) => c.user.login));
  const signed = new Set(theirs.filter((c) => SIGNOFF.test(c.commit.message)).map(authorKey));
  const missing = new Map();
  let viaConsent = false;
  for (const c of theirs) {
    const k = authorKey(c);
    if (signed.has(k)) continue;
    if (consenters.has(k)) { viaConsent = true; continue; }
    if (!missing.has(k)) missing.set(k, c);
  }
  const unsigned = [...missing.values()];
  if (unsigned.length) return { ok: false, reason: 'unsigned', unsigned };
  return { ok: true, reason: viaConsent ? 'consent' : 'signed', unsigned };
}

function failBody(unsigned, repoUrl = 'https://github.com/ikari-pl/konCePCja') {
  const list = unsigned.map((c) => `- ${authorKey(c).replace(/[<>]/g, '')}`).join('\n');
  return `${MARKER}
## Legalese, sorry

Thank you for the pull request! Before it can be merged there is one bit of
paperwork. konCePCja is not under an open-source license; it uses its own
[konCePCja Source License](${repoUrl}/blob/HEAD/LICENSE.md). So the project needs
your permission to include your change, and the way you give it is a
\`Signed-off-by\` line on a commit; one per contributor in the pull request
is enough. Your sign-off means you agree to the
[inbound license grant](${repoUrl}/blob/HEAD/CONTRIBUTING.md#inbound-license-grant):
you keep the copyright to your work, and the project may use, change and
distribute it.

Still needed from:

${list}

**Any one of these fixes it:**

1. Add one signed-off commit (it can be empty) and push:
   \`\`\`
   git commit --allow-empty -s -m "Sign off"
   git push
   \`\`\`
   For future work, \`git commit -s\` adds the line for you.
2. Or comment on this pull request with exactly:
   > ${CONSENT}
3. Or sign off the existing commits: \`git rebase --signoff master\`, then
   \`git push --force-with-lease\`.

Any of these covers all your commits in this pull request.

This check runs again on every push and on your comment. Thanks for bearing
with the legalese.`;
}

function passBody(reason) {
  const how = reason === 'consent' ? 'Your consent comment covers your commits' : 'Everyone in this pull request has signed off';
  return `${MARKER}
## Legalese, sorted

${how}. Thank you!`;
}

// Posts the "DCO" status, unless the commit already carries the same one:
// every status is an event other integrations react to.
async function setStatus({ github, context, core }, sha, state, description) {
  const { data } = await github.rest.repos.getCombinedStatusForRef(
    { ...context.repo, ref: sha, per_page: 100 });
  const now = data.statuses.find((s) => s.context === 'DCO');
  if (now && now.state === state && now.description === description) {
    core.info('The DCO status is already up to date');
    return;
  }
  await github.rest.repos.createCommitStatus(
    { ...context.repo, sha, context: 'DCO', state, description });
}

async function run({ github, context, core }) {
  const pr = context.payload.pull_request ||
    (await github.rest.pulls.get({ ...context.repo, pull_number: context.payload.issue.number })).data;
  const commits = await github.paginate(github.rest.pulls.listCommits,
    { ...context.repo, pull_number: pr.number, per_page: 100 });
  const comments = await github.paginate(github.rest.issues.listComments,
    { ...context.repo, issue_number: pr.number, per_page: 100 });
  const d = decide({ owner: context.repo.owner, commits, comments });
  core.info(`DCO: ${d.reason}; ${d.unsigned.length} contributor(s) without a sign-off`);
  if (d.reason === 'owner') {
    await setStatus({ github, context, core }, pr.head.sha, 'success',
      "All commits are the repository owner's");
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
  await setStatus({ github, context, core }, pr.head.sha, d.ok ? 'success' : 'failure',
    d.ok ? (d.reason === 'consent' ? 'Consent comment on file' : 'Every contributor signed off')
         : `Sign-off missing from ${d.unsigned.length} contributor(s)`);
}

module.exports = { run, decide, failBody, passBody, CONSENT };

if (require.main === module) {
  const { execFileSync } = require('child_process');
  const pr = process.argv[2];
  const repo = process.argv[3] || 'ikari-pl/konCePCja';
  const gh = (p) => JSON.parse(execFileSync('gh', ['api', '--paginate', '--slurp', p]).toString()).flat();
  const info = JSON.parse(execFileSync('gh', ['api', `repos/${repo}/pulls/${pr}`]).toString());
  const d = decide({
    owner: repo.split('/')[0],
    commits: gh(`repos/${repo}/pulls/${pr}/commits?per_page=100`),
    comments: gh(`repos/${repo}/issues/${pr}/comments?per_page=100`),
  });
  console.log(`#${pr} by ${info.user.login} (${info.author_association}): ok=${d.ok} reason=${d.reason} missing=${d.unsigned.map((c) => c.author ? c.author.login : '?').join(',')}`);
}
