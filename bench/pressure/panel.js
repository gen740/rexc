(() => {
  const panel = document.querySelector('#pressure');
  const get = name => document.getElementById('pressure-' + name);
  const {engines, lengths, cases, hosts} = JSON.parse(get('data').textContent);
  const select = get('pattern');
  const number = x => x.toLocaleString('en-US');
  const time = ns => {
    if (typeof ns === 'string') return ns === 'skipped' ? '—' : ns;
    const unit = Math.min(3, Math.floor(Math.log10(Math.max(1, Math.abs(ns))) / 3));
    const value = Math.abs(ns) / 1000 ** unit;
    return value.toFixed(value < 100 ? 2 : 1) + ' ' + ['ns','µs','ms','s'][unit] + (ns < 0 ? '†' : '');
  };
  const search = key => key.startsWith('cache');
  const query = new URLSearchParams(location.search);
  let outcome = query.get('outcome') === 'hit' ? 'hit' : 'miss', focus = -1;
  for (const [family, label] of Object.entries({repeat:'Nested repeats', states:'State growth', empty:'Empty paths'})) {
    const group = document.createElement('optgroup');
    group.label = label;
    for (const [key, [type, pattern, count]] of Object.entries(cases)) {
      const suffix = key === 'cache_overflow' ? ' · cache overflow' : key === 'choice_periodic' ? ' · alternating ab' : key === 'choice_tags' ? ' · uniform a'
        : count ? ' · ' + count + (count === 1 ? ' group' : ' groups') : '';
      if (type === family) group.append(new Option(pattern + suffix, key));
    }
    select.append(group);
  }
  select.value = Object.hasOwn(cases, query.get('case')) ? query.get('case') : 'greedy_tags';
  if (query.get('cpu') === 'x86-64') platform(true);

  // The same geometry identifies a series on the plot, in the legend,
  // in the ranking and in the table, including when printed in grayscale.
  const styles = [
    ['var(--green)', 'none', 'M-6 0a6 6 0 1 0 12 0a6 6 0 1 0 -12 0', 'circle'],
    ['var(--accent)', '10 4', 'M0 -4L4 3H-4Z', 'triangle'],
    ['var(--violet)', '3 3', 'M-4 -4H4V4H-4Z', 'square'],
    ['var(--blue)', '9 3 2 3', 'M0 -5L5 0L0 5L-5 0Z', 'diamond'],
    ['var(--rose)', '1 4', 'M-5 0H5M0 -5V5', 'plus'],
    ['var(--gold)', '6 3', 'M-4 -4L4 4M-4 4L4 -4', 'cross'],
    ['var(--sub)', '11 3 2 3 2 3', 'M-5 -4H5L0 5Z', 'inverted triangle']
  ];
  function symbol(i, line = false) {
    const [color, dash, shape] = styles[i];
    const width = line ? 38 : 16;
    return `<svg aria-hidden="true" width="${width}" height="16" viewBox="-${width / 2} -8 ${width} 16"
      stroke="${color}" stroke-width="2" stroke-linejoin="round" stroke-linecap="round">
      ${line ? `<path d="M-18 0H18" stroke-dasharray="${dash}"/>` : ''}
      <path d="${shape}" fill="var(--paper)"/></svg>`;
  }

  const x = n => 74 + (Math.log2(n) - 4) * 42;
  const chart = get('chart');
  chart.onclick = event => {
    const pos = new DOMPoint(event.clientX, event.clientY).matrixTransform(chart.getScreenCTM().inverse());
    size.value = lengths.reduce((a,b) => Math.abs(x(a)-pos.x) <= Math.abs(x(b)-pos.x) ? a : b);
    draw();
  };

  function plot(series, key) {
    // Use one log domain for both processors. Discard status labels and
    // remove the sign flag for engines with different capture semantics.
    const times = hosts.flatMap(h => h[key][outcome][0].flat())
      .filter(v => typeof v === 'number').map(Math.abs);
    const low = Math.floor(Math.log10(Math.min(...times)));
    const high = Math.max(low + 2, Math.ceil(Math.log10(Math.max(...times))));
    const y = ns => 278 - (Math.log10(Math.abs(ns)) - low) * 256 / (high - low);
    let svg = '';
    for (let tick = low; tick <= high; ++tick) {
      const ns = 10 ** tick;
      svg += `<path d="M74 ${y(ns)}H578" stroke="var(--line)"/>
        <text x="63" y="${y(ns)+4}" text-anchor="end">${time(ns).replace(/\.0+ /, ' ')}</text>`;
    }
    const selected = Number(size.value);
    svg += `<path d="M${x(selected)} 14V285" stroke="var(--sub)" stroke-dasharray="3 5"/>`;
    for (const n of lengths) {
      if (n === selected || n >= 64 || (n === 16 && selected !== 24))
        svg += `<text x="${x(n)}" y="306" text-anchor="middle" font-weight="${n === selected ? 750 : 400}">${number(n)}</text>`;
    }
    // Draw the highlighted engine last, so coincident timings stay inspectable.
    const order = [2,3,4,5,6,0,1].filter(i => i !== focus);
    if (focus >= 0) order.push(focus);
    for (const i of order) {
      const [color, dash, shape] = styles[i];
      const values = series[i];
      const points = values.flatMap((v,j) => typeof v === 'number' ? [[x(lengths[j]), y(v), j]] : []);
      const path = points.map(([a,b]) => a + ',' + b).join(' ');
      const dots = points.map(([a,b,j]) =>
        `<path transform="translate(${a} ${b}) scale(${i === focus ? 1.35 : 1})" d="${shape}">
          <title>${engines[i]} · n = ${number(lengths[j])} · ${time(values[j])}</title></path>`).join('');
      svg += `<g stroke="${color}" stroke-linecap="round" stroke-linejoin="round" stroke-width="2"
          fill="var(--paper)" opacity="${focus < 0 || focus === i ? 1 : .12}">
        <polyline points="${path}" fill="none" stroke-dasharray="${dash}" stroke-width="${i === focus ? 3 : 1.7}"/>${dots}</g>`;
    }
    chart.innerHTML = svg;
  }
  const size = get('size');
  lengths.forEach(n => size.append(new Option(number(n), n)));
  const requested = Number(query.get('n'));
  size.value = lengths.includes(requested) ? requested : lengths[lengths.length - 1];
  size.onchange = draw;

  function explain(key, series, diagnostics) {
    const pairs = diagnostics.map(engine => engine[size.selectedIndex]);
    const [before, after] = pairs[0];
    const why = after[3]
      ? 'Both runners resume at the failed transition. Static now skips repeated bytes along a proven cycle before the cache fills.'
      : search(key) && key !== 'cache_overflow'
      ? 'The final byte must end the run. A class scan now locates the boundary and checks the suffix there, without allocating any DFA states.'
      : key === 'cache_overflow'
      ? 'Unequal branch widths keep the ordered search path active. Short inputs use the NFA directly.'
      : cases[key][0] === 'states'
      ? 'A full match fixes the suffix position. A vector scan checks contiguous byte ranges in the prefix.'
      : outcome === 'miss' && cases[key][2] && after[7] === 0 && after[1] === 0
      ? 'The input was rejected before starting the capture NFA. Full matches can use a required byte, a short Boolean check or a two-byte suffix check.'
      : outcome === 'hit' && cases[key][2] && pairs.every(([,r]) => r[7] === 0 && r[1] === 0)
      ? 'The DFA verifies the match. The engine derives capture boundaries from the span and, when needed, the DFA state. No capture threads are copied.' +
        (key === 'split_tags' ? ' Every plotted hit starts with at least 16 identical bytes. Once the DFA loops back to the same state, it skips the rest of that verified prefix and checks the run in 32-byte blocks.' : '')
      : key === 'choice_periodic'
      ? 'The same expression runs on alternating bytes. Skipping a pair requires the same ordered threads and stable capture updates across two cycles.'
      : after[1] < before[1]
      ? 'Stable capture updates let the runner skip repeated bytes and update the live offsets once.'
      : !cases[key][2]
      ? 'If the first 16 bytes are identical, the DFA can skip the rest of that prefix once a transition returns to its source state.'
      : 'Counters come from a separate instrumented run. A zero means this path did not use that operation.';
    const metrics = [['Median time', 0], ['NFA visits', 7], ['Slot copies', 1], ['Logical bytes', 2],
                     ['Lazy DFA steps', 6], ['Fallbacks', 3], ['Fallback byte', 4], ['Resume byte', 5]];
    const panels = pairs.map(([old, current], i) => {
      const rows = metrics.filter(([,j]) => j < 3 || j === 7 || old[j] || current[j]).map(([label,j]) => {
        const format = j ? number : time;
        return `<dt>${label}</dt><dd>${format(old[j])} → ${format(current[j])}</dd>`;
      });
      return `<div><b>${engines[i]}</b><dl>${rows.join('')}</dl></div>`;
    });
    get('diagnostics').innerHTML = `<p>${why}</p><div class="counters">${panels.join('')}</div>`;
    // Rank only completed calls with the same capture signature.
    const results = series.map((values,i) => ({i, ns:values[size.selectedIndex]}));
    const comparable = r => r.ns > 0;
    const ranked = results.filter(comparable).sort((a,b) => a.ns - b.ns);
    const fastest = ranked[0].ns;
    const label = row => {
      if (!comparable(row)) return typeof row.ns === 'number' ? 'groups differ' : row.ns === 'skipped' ? 'skipped' : '';
      return row.ns === fastest ? 'fastest' : (row.ns / fastest).toLocaleString('en-US', {maximumFractionDigits:2}) + '×';
    };
    const items = [...ranked, ...results.filter(r => !comparable(r))].map(r =>
      `<li><span>${symbol(r.i)}${engines[r.i]}</span>
        <b>${time(r.ns)}</b><small>${label(r)}</small></li>`).join('');
    get('insight').innerHTML = `<div class="kicker">Engine comparison · n = ${number(Number(size.value))}</div>
      <ul>${items}</ul><small>Time relative to the fastest equivalent result. Lower is better.</small>`;
  }

  function draw() {
    const key = select.value;
    const [family, , count] = cases[key];
    const host = Number(document.body.classList.contains('x86'));
    const [series, diagnostics] = hosts[host][key][outcome];
    panel.querySelectorAll('[data-case]').forEach(b => b.setAttribute('aria-pressed', cases[b.dataset.case][0] === family));
    panel.querySelectorAll('[data-outcome]').forEach(b => b.setAttribute('aria-pressed', b.dataset.outcome === outcome));
    const subject = family === 'states' ? (['cache_late','cache_overflow'].includes(key) && Number(size.value) > 256 ? 'Long uniform prefix, varied tail' : 'Overlapping a/b windows')
      : key === 'choice_periodic' ? 'Alternating ab with a final ac or !c'
      : key.startsWith('equals') ? 'Run of a with or without a central =' : 'Run of a with the required final literal on both outcomes';
    get('note').textContent = [host ? 'x86-64' : 'ARM64', search(key) ? 'Search' : 'Full match',
      count ? 'Capture spans' : 'Boolean', subject, 'n + 2 bytes'].join(' · ');
    const params = new URLSearchParams({case: key, outcome, n: size.value, cpu: host ? 'x86-64' : 'arm64'});
    get('link').href = '?' + params + '#stress';
    plot(series, key);
    explain(key, series, diagnostics);
    const heading = lengths.map(n => `<th scope="col" class="${n === Number(size.value) ? 'selected' : ''}">${number(n)}</th>`).join('');
    const rows = series.map((values,i) => `<tr><th scope="row">${symbol(i)}${engines[i]}</th>` +
      values.map((v,j) => `<td class="${j === size.selectedIndex ? 'selected ' : ''}${typeof v === 'number' ? '' : 'muted'}">${time(v)}</td>`).join('') + '</tr>').join('');
    get('values').innerHTML = `<table><thead><tr><th scope="col">Engine / n</th>${heading}</tr></thead><tbody>${rows}</tbody></table>`;
    get('legend').querySelectorAll('button').forEach((b,i) => b.setAttribute('aria-pressed', focus === i));
  }

  engines.forEach((name,i) => {
    const b = document.createElement('button');
    b.innerHTML = symbol(i, true) + name;
    b.setAttribute('aria-label', `Highlight ${name} · ${styles[i][3]}`);
    b.onclick = () => { focus = focus === i ? -1 : i; draw(); };
    get('legend').append(b);
  });
  panel.querySelectorAll('[data-case]').forEach(b => b.onclick = () => {
    select.value = b.dataset.case;
    outcome = select.value === 'greedy_tags' ? 'miss' : 'hit';
    draw();
  });
  panel.querySelectorAll('[data-outcome]').forEach(b => b.onclick = () => { outcome = b.dataset.outcome; draw(); });
  document.querySelectorAll('.platform button').forEach(b => b.addEventListener('click', draw));
  select.onchange = draw;
  draw();
})();
