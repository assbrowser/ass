// ass live agent viewport overlay (chrome://ass-agent-overlay/).
//
// Receives live agent state via `window.assAgentOverlayUpdate(payload)` from
// `AssAgentOverlayWidget` (C++) and renders the full-viewport BorderBeam +
// monochrome ThinkingOrb HUD chip. Also supports standalone loopback preview
// via ?demo=1&tone=dark|light&state=searching&name=Claude&action=Searching.

import {
  updateThinkingOrb,
  unmountThinkingOrb,
  orbStateFromAction,
} from '../thinking-orb.js';

const frame = document.getElementById('frame');
const hud = document.getElementById('hud');
const orb = document.getElementById('orb');
const nameEl = document.getElementById('name');
const actionEl = document.getElementById('action');

function applyState(payload) {
  const active = Boolean(payload && payload.active);
  const paused = Boolean(payload && payload.paused);
  if (payload && typeof payload.dark === 'boolean') {
    document.documentElement.dataset.polarity = payload.dark ? 'dark' : 'light';
    document.documentElement.dataset.tone = payload.dark ? 'dark' : 'light';
  }
  frame.dataset.beamActive = active ? 'true' : 'false';
  frame.dataset.beamPaused = paused ? 'true' : 'false';
  if (!active) {
    hud.hidden = true;
    unmountThinkingOrb(orb);
    return;
  }
  const clientName = (payload.clientName || 'Local agent').trim();
  const liveAction = (payload.liveAction || '').trim();
  const sub = paused ? 'Paused' : liveAction || 'Controlling this tab';
  nameEl.textContent = clientName;
  actionEl.textContent = sub;
  hud.dataset.paused = paused ? 'true' : 'false';
  hud.hidden = false;
  const orbState = payload.orbState || orbStateFromAction(liveAction, paused);
  updateThinkingOrb(orb, {
    size: 20,
    displaySize: 20,
    speed: 0.55,
    state: orbState,
    paused,
  });
}

window.assAgentOverlayUpdate = applyState;

const params = new URLSearchParams(location.search);
if (params.get('demo') === '1') {
  const tone = params.get('tone');
  const dark = tone === 'dark';
  applyState({
    active: true,
    dark,
    paused: params.get('paused') === '1',
    clientName: params.get('name') || 'Claude',
    liveAction: params.get('action') || 'Searching pricing table',
    orbState: params.get('state') || undefined,
  });
}
