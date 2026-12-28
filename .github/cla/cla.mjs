// Checks that everyone who wrote a pull request signed CLA.md, and records the signatures. No dependency.
// Run by .github/workflows/cla.yml, from the default branch: it never reads or runs a file of the pull request.
import { createHash } from 'node:crypto'
import { readFileSync } from 'node:fs'

export const SENTENCE = 'I have read the SolidPing CLA and I agree to it.'
const MARKER = '<!-- solidping-cla -->'
const BRANCH = 'cla-signatures'
const BOT = 'github-actions[bot]'

const { env } = process
const api = env.GITHUB_API_URL ?? 'https://api.github.com'
const repo = env.GITHUB_REPOSITORY
// Several repositories can share their signatures: CLA_STORE_REPO, with a token that can write to it.
const store = { repo: env.CLA_STORE_REPO || repo, token: env.CLA_STORE_TOKEN || env.GITHUB_TOKEN }
const exempt = new Set((env.CLA_EXEMPT ?? '').toLowerCase().split(/[\s,]+/).filter(Boolean))

const text = readFileSync(new URL('../../CLA.md', import.meta.url), 'utf8')
const version = text.match(/^Version ([\w.-]+)$/m)[1]
const claUrl = `${env.GITHUB_SERVER_URL ?? 'https://github.com'}/${repo}/blob/HEAD/CLA.md`

// Answers null for a status in `allow`. Any other error stops the run: no status, so nothing merges.
async function call(method, path, { body, allow = [], token = env.GITHUB_TOKEN } = {}) {
  const url = path.startsWith('http') ? path : api + path
  const res = await fetch(url, {
    method,
    headers: { authorization: `Bearer ${token}`, accept: 'application/vnd.github+json' },
    body: body && JSON.stringify(body),
  })
  if (allow.includes(res.status)) return null
  if (!res.ok) throw new Error(`${method} ${url}: ${res.status} ${await res.text()}`)
  return res.status === 204 ? null : res.json()
}

async function pages(path) {
  const all = []
  for (let page = 1; ; page++) {
    const list = await call('GET', `${path}${path.includes('?') ? '&' : '?'}per_page=100&page=${page}`)
    all.push(...list)
    if (list.length < 100) return all
  }
}

// The authors of the commits, "Co-authored-by" lines included: GitHub links both to accounts.
async function commitAuthors(number) {
  const query = `query($owner: String!, $name: String!, $number: Int!, $after: String) {
    repository(owner: $owner, name: $name) { pullRequest(number: $number) {
      commits(first: 100, after: $after) {
        pageInfo { hasNextPage endCursor }
        nodes { commit { oid authors(first: 100) { nodes { email user { login databaseId } } } } }
      } } } }`
  const [owner, name] = repo.split('/')
  const found = []
  for (let after = null; ; ) {
    const res = await call('POST', env.GITHUB_GRAPHQL_URL ?? `${api}/graphql`, {
      body: { query, variables: { owner, name, number, after } },
    })
    if (res.errors) throw new Error(JSON.stringify(res.errors))
    const { nodes, pageInfo } = res.data.repository.pullRequest.commits
    for (const { commit } of nodes)
      for (const { email, user } of commit.authors.nodes) found.push({ sha: commit.oid, email, user })
    if (!pageInfo.hasNextPage) return found
    after = pageInfo.endCursor
  }
}

// Who has to sign: { people: Map(id -> login), unknown: commits whose author has no GitHub account }.
async function signers(pr) {
  const people = new Map()
  const unknown = new Set()
  const add = (id, login) => exempt.has(login.toLowerCase()) || people.set(id, login)
  add(pr.user.id, pr.user.login)
  for (const { sha, email, user } of await commitAuthors(pr.number)) {
    if (user) {
      add(user.databaseId, user.login)
      continue
    }
    if (exempt.has((email ?? '').toLowerCase())) continue
    // Bots, and accounts GitHub did not link: 123+login@users.noreply.github.com
    const [, id, login] = (email ?? '').match(/^(?:(\d+)\+)?([\w-]+(?:\[bot\])?)@users\.noreply\.github\.com$/i) ?? []
    if (login && exempt.has(login.toLowerCase())) continue
    if (id) add(Number(id), login)
    else {
      const account = login && (await call('GET', `/users/${login}`, { allow: [404] }))
      if (account) add(account.id, account.login)
      else unknown.add(sha)
    }
  }
  return { people, unknown: [...unknown] }
}

const file = (id) => `/repos/${store.repo}/contents/signatures/${version}/${id}.json`

const signed = async (id) =>
  (await call('GET', `${file(id)}?ref=${BRANCH}`, { allow: [404], token: store.token })) !== null

async function record(comment) {
  const { id, login } = comment.user
  const content = `${JSON.stringify(
    {
      id,
      login,
      date: comment.created_at,
      version,
      sha256: createHash('sha256').update(text).digest('hex'),
      comment: comment.html_url,
      text: comment.body.trim(),
    },
    null,
    2,
  )}\n`
  const message = `${login} signed the CLA ${version}`
  // Two people can sign at the same second: the one who loses tries again.
  for (let attempt = 0; attempt < 5; attempt++) {
    if (await signed(id)) return
    const post = (path, body, allow) =>
      call('POST', `/repos/${store.repo}/git/${path}`, { body, allow, token: store.token })
    if (await call('GET', `/repos/${store.repo}/git/ref/heads/${BRANCH}`, { allow: [404], token: store.token })) {
      const body = { message, branch: BRANCH, content: Buffer.from(content).toString('base64') }
      await call('PUT', file(id), { body, allow: [409, 422], token: store.token })
    } else {
      // The first signature creates the branch, with no history in common with the code.
      const entry = { path: `signatures/${version}/${id}.json`, mode: '100644', type: 'blob', content }
      const tree = await post('trees', { tree: [entry] })
      const commit = await post('commits', { message, tree: tree.sha, parents: [] })
      await post('refs', { ref: `refs/heads/${BRANCH}`, sha: commit.sha }, [422])
    }
  }
  if (!(await signed(id))) throw new Error(`the signature of ${login} could not be saved`)
}

function message(missing, unknown) {
  if (!missing.length && !unknown.length) return `${MARKER}\nEveryone signed the [CLA](${claUrl}). Thank you!`
  const parts = [MARKER, `Thank you for this contribution! Before we can merge it, we need a signature.`]
  if (missing.length)
    parts.push(
      `${missing.map((login) => `@${login}`).join(', ')}: please read our [Contributor License Agreement](${claUrl}). ` +
        'You keep your copyright, your work stays open source, and every feature stays open to everyone, SSO included. ' +
        'The agreement lets us make large companies pay ' +
        '(more than 30 users), and sell a commercial license to those that refuse the AGPL. ' +
        'It covers all the SolidPing projects. If you agree, post this comment:',
      `\`\`\`\n${SENTENCE}\n\`\`\``,
    )
  if (unknown.length)
    parts.push(
      `The author of these commits has no GitHub account that we can find: ${unknown.map((sha) => sha.slice(0, 8)).join(', ')}. ` +
        'Add the email address of the commits to your GitHub account, or change their author.',
    )
  parts.push('To check again, comment `/cla`.')
  return parts.join('\n\n')
}

async function check(pr) {
  const { people, unknown } = await signers(pr)
  const missing = []
  for (const [id, login] of people) if (!(await signed(id))) missing.push(login)
  const ok = !missing.length && !unknown.length

  const comments = await pages(`/repos/${repo}/issues/${pr.number}/comments`)
  const ours = comments.find((c) => c.user?.login === BOT && c.body.startsWith(MARKER))
  const body = message(missing, unknown)
  if (ours && ours.body !== body) await call('PATCH', `/repos/${repo}/issues/comments/${ours.id}`, { body: { body } })
  if (!ours && !ok) await call('POST', `/repos/${repo}/issues/${pr.number}/comments`, { body: { body } })

  const description = ok
    ? 'Signed by everyone who has to'
    : missing.length
      ? `Waiting for the signature of ${missing.join(', ')}`
      : 'A commit has an unknown author'
  await call('POST', `/repos/${repo}/statuses/${pr.head.sha}`, {
    body: { context: 'CLA', state: ok ? 'success' : 'pending', description: description.slice(0, 140), target_url: claUrl },
  })
  console.log(`#${pr.number}: ${description}`)
}

const normalize = (body) => body.trim().replace(/\s+/g, ' ').replace(/\.$/, '').toLowerCase()

export async function run(name, event) {
  if (name === 'pull_request_target') return check(event.pull_request)

  const { issue, comment } = event
  const signing = normalize(comment.body) === normalize(SENTENCE)
  if (!signing && comment.body.trim() !== '/cla') return
  const pr = issue.pull_request && (await call('GET', `/repos/${repo}/pulls/${issue.number}`))
  if (signing) {
    // On an issue labelled `cla`, anyone can sign, for what they contributed before.
    const expected = pr ? (await signers(pr)).people.has(comment.user.id) : issue.labels.some((l) => l.name === 'cla')
    if (!expected) return console.log(`${comment.user.login} has nothing to sign here`)
    await record(comment)
    await call('POST', `/repos/${repo}/issues/comments/${comment.id}/reactions`, { body: { content: '+1' } })
    for (const other of await pages(`/repos/${repo}/pulls?state=open`))
      if (other.user.id === comment.user.id && other.number !== issue.number) await check(other)
  }
  if (pr?.state === 'open') await check(pr)
}

if (process.argv[1] === import.meta.filename)
  await run(env.GITHUB_EVENT_NAME, JSON.parse(readFileSync(env.GITHUB_EVENT_PATH, 'utf8')))
