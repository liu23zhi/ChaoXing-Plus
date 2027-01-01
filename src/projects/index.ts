import type { ProjectDefinition } from '../runtime/index.js';
import { CXProject } from './cx.js';
import { CommonProject } from './common.js';
import { BackgroundProject } from './background.js';

export { CXProject } from './cx.js';
export { CommonProject } from './common.js';
export { BackgroundProject } from './background.js';

export function definedProjects(): ProjectDefinition[] {
  // Generic panels are local UI and must be registered before any project
  // hook that can wait on a remote resource or a long-running page workflow.
  // CXProject's optional encrypted-font lookup and study loop must never hold
  // the work-results panel hostage when the network is slow or unavailable.
  return [CommonProject, CXProject, BackgroundProject];
}
