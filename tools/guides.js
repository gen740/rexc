// Keep examples readable and selectable even without clipboard access.
if (navigator.clipboard) {
  for (const figure of document.querySelectorAll('.listing')) {
    const code = figure.querySelector('pre code');
    const button = document.createElement('button');
    button.type = 'button';
    button.textContent = 'Copy';
    button.setAttribute('aria-live', 'polite');
    let reset;
    button.addEventListener('click', async () => {
      try {
        await navigator.clipboard.writeText(code.textContent);
        button.textContent = 'Copied';
      } catch {
        const range = document.createRange();
        range.selectNodeContents(code);
        const selection = window.getSelection();
        selection.removeAllRanges();
        selection.addRange(range);
        button.textContent = 'Selected';
      }
      clearTimeout(reset);
      reset = setTimeout(() => { button.textContent = 'Copy'; }, 2000);
    });
    figure.querySelector('figcaption').append(button);
  }
}

const sections = [...document.querySelectorAll('.outline a[href^="#"]')]
  .map(link => ({ link, heading: document.getElementById(link.hash.slice(1)) }))
  .filter(item => item.heading);
if (sections.length) {
  let current;
  function updateOutline() {
    const bottom = window.scrollY + window.innerHeight >= document.documentElement.scrollHeight - 2;
    const active = sections.filter(item => bottom || item.heading.getBoundingClientRect().top <= 100).pop();
    if (active === current) return;
    current?.link.removeAttribute('aria-current');
    active?.link.setAttribute('aria-current', 'location');
    current = active;
  }
  window.addEventListener('scroll', updateOutline, { passive: true });
  window.addEventListener('resize', updateOutline);
  updateOutline();
}

// Old implementation.html bookmarks now point into individual chapters.
function openChapter() {
  const link = document.getElementById(location.hash.slice(1));
  if (link?.matches('a.moved')) location.replace(link.href);
}
if (document.querySelector('a.moved')) {
  window.addEventListener('hashchange', openChapter);
  openChapter();
}
