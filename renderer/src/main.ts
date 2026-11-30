import './styles.css';

import { mountAuthorBar } from './components/author-bar';
import { mountTitleBar } from './components/title-bar';

const api = window.api;

const titleHost = document.querySelector<HTMLElement>('#title-left');
if (titleHost) mountTitleBar(titleHost, api);

const authorHost = document.querySelector<HTMLElement>('#author-bar');
if (authorHost) mountAuthorBar(authorHost, api);

document.querySelectorAll<HTMLButtonElement>('[data-window-action]').forEach((button) => {
  button.addEventListener('click', () => {
    switch (button.dataset.windowAction) {
      case 'minimize':
        api.minimizeWindow();
        break;
      case 'maximize':
        api.toggleMaximizeWindow();
        break;
      case 'close':
        api.closeWindow();
        break;
      default:
        break;
    }
  });
});

const tabs = Array.from(document.querySelectorAll<HTMLButtonElement>('[role="tab"]'));

function activateTab(target: HTMLButtonElement): void {
  for (const tab of tabs) {
    const active = tab === target;
    tab.setAttribute('aria-selected', active ? 'true' : 'false');
    tab.tabIndex = active ? 0 : -1;
    tab.classList.toggle('is-active', active);
    const panelId = tab.getAttribute('aria-controls');
    if (!panelId) continue;
    const panel = document.getElementById(panelId);
    if (panel instanceof HTMLElement) panel.hidden = !active;
  }
}

for (const tab of tabs) {
  tab.addEventListener('click', () => activateTab(tab));
  tab.addEventListener('keydown', (event: KeyboardEvent) => {
    if (event.key !== 'ArrowLeft' && event.key !== 'ArrowRight') return;
    event.preventDefault();
    const index = tabs.indexOf(tab);
    const nextIndex =
      event.key === 'ArrowRight'
        ? (index + 1) % tabs.length
        : (index - 1 + tabs.length) % tabs.length;
    const next = tabs[nextIndex];
    if (next) {
      next.focus();
      activateTab(next);
    }
  });
}
