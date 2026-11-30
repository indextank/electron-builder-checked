import { GITHUB_REPOSITORY_URL } from './channels';

/**
 * The renderer must never be able to open arbitrary URLs. The main process calls
 * this before shell.openExternal; only the project repository is allowed.
 */
export function isAllowedExternalUrl(value: unknown): value is string {
  return typeof value === 'string' && value === GITHUB_REPOSITORY_URL;
}
