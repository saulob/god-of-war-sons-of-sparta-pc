import { execFileSync } from 'node:child_process';
import * as moduleLoader from 'node:module';
import { fileURLToPath } from 'node:url';

const repo = process.env.SOS_SOURCE_ROOT ?? fileURLToPath(new URL('../../../', import.meta.url));

export function registerWorkerModules() {
  if (moduleLoader.registerHooks) moduleLoader.registerHooks({ load, resolve });
  else moduleLoader.register(import.meta.url);
}

export function resolve(specifier, context, nextResolve) {
  if (specifier === 'cloudflare:workers') {
    return { shortCircuit: true, url: 'data:text/javascript,export class DurableObject { constructor(ctx, env) { this.ctx = ctx; this.env = env; } }' };
  }
  if (specifier.startsWith('release-worker://')) return { shortCircuit: true, url: specifier };
  if (context.parentURL?.startsWith('release-worker://') && specifier.startsWith('./')) {
    return { shortCircuit: true, url: new URL(specifier, context.parentURL).href };
  }
  return nextResolve(specifier, context);
}

export function load(url, context, nextLoad) {
  if (!url.startsWith('release-worker://')) return nextLoad(url, context);
  const { hostname, pathname } = new URL(url);
  const folder = hostname.startsWith('v0.1.') ? 'server/bug-report' : 'server/lobby';
  const source = execFileSync('git', ['show', `${hostname}:${folder}${pathname}`], { cwd: repo, encoding: 'utf8' });
  return { shortCircuit: true, format: 'module', source };
}
