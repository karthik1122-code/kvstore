// Page motion, on Motion (motion.dev). Everything is visible without this file; it only adds the arrival.
import { animate, inView, scroll, stagger } from './motion.js';

export const still = matchMedia('(prefers-reduced-motion: reduce)').matches;
const EASE = [.22, 1, .36, 1];
const below = el => el.getBoundingClientRect().top > innerHeight * .92;

/** Cuts the headline in half, like a write that was interrupted, then heals it. A copy of the lower half slides back into place. */
function headline(el, delay = 0) {
  const low = el.cloneNode(true), at = getComputedStyle(el); low.setAttribute('aria-hidden', 'true'); low.removeAttribute('id');
  const box = document.createElement('div'); el.replaceWith(box); box.append(el, low); box.style.cssText = `position:relative;display:${at.display === 'inline' ? 'inline-block' : 'block'}`; low.style.cssText += `;position:absolute;inset:0;margin:0;opacity:1;width:100%`; box.style.margin = at.margin; el.style.margin = 0;
  const cut = 'polygon(-5% -20%,105% -20%,105% 47%,78% 52%,55% 46%,30% 54%,-5% 49%)', rest = 'polygon(-5% 49%,30% 54%,55% 46%,78% 52%,105% 47%,105% 130%,-5% 130%)'; el.style.clipPath = cut; low.style.clipPath = rest;
  animate(el, { x: [0, -26, -26, 0], y: [0, -7, -7, 0], opacity: [0, 1, 1, 1] }, { duration: 1.45, delay, times: [0, .18, .62, 1], ease: EASE });
  animate(low, { x: [0, 30, 30, 0], y: [0, 9, 9, 0], opacity: [0, 1, 1, 1] }, { duration: 1.45, delay, times: [0, .18, .62, 1], ease: EASE }).finished.then(() => { low.remove(); el.style.clipPath = ''; });
}

export function reveal() {
  if (still) return;
  const h1 = document.querySelector('h1'); if (h1) headline(h1);
  const first = document.querySelectorAll('[data-first]'); if (first.length) animate(first, { opacity: [0, 1], y: [18, 0] }, { duration: .8, delay: stagger(.09, { startDelay: .35 }), ease: EASE });
  document.querySelectorAll('h2').forEach(h => { if (below(h)) { h.style.opacity = 0; inView(h, () => { h.style.opacity = 1; headline(h); }, { margin: '0px 0px -12% 0px' }); } });
  document.querySelectorAll('[data-group]').forEach(g => { const kids = [...g.children]; if (!below(g)) return; kids.forEach(k => { k.style.opacity = 0; }); inView(g, () => { animate(kids, { opacity: [0, 1], y: [44, 0] }, { duration: .9, delay: stagger(.1), ease: EASE }); }, { margin: '0px 0px -12% 0px' }); });

  // The picture drifts inside its frame, and the window tips upright as it is scrolled into view.
  document.querySelectorAll('[data-frame]').forEach(f => {
    const pic = f.querySelector('[data-pic]'), win = f.querySelector('[data-win]');
    if (pic) scroll(animate(pic, { y: ['-5%', '5%'], scale: [1.14, 1.06] }, { ease: 'linear' }), { target: f, offset: ['start end', 'end start'] });
    if (win) { animate(win, { opacity: [0, 1], y: [120, 0] }, { duration: 1.2, delay: .45, ease: EASE }); scroll(animate(win.firstElementChild, { rotateX: [16, 0], scale: [.95, 1] }, { ease: 'linear' }), { target: f, offset: ['start end', 'start 12%'] }); }
  });
}
export { animate, inView, scroll, stagger };
