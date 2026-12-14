(() => {
  const panel = document.querySelector('#pressure');
  const get = name => document.getElementById('pressure-' + name);
  const {engines, lengths, cases, hosts} = JSON.parse(get('data').textContent);
  const select = get('pattern');
  const colors = ['var(--green)', 'var(--accent)', '#9580cb', '#4494c6', '#ce636f', '#b09841', 'var(--sub)'];
  const number = x => x.toLocaleString('en-US');
  const time = ns => {
    if (typeof ns === 'string') return ns === 'skipped' ? '—' : ns;
    const unit = Math.min(3, Math.floor(Math.log10(Math.max(1, Math.abs(ns))) / 3));
    const value = Math.abs(ns) / 1000 ** unit;
    return value.toFixed(value < 100 ? 2 : 1) + ' ' + ['ns','µs','ms','s'][unit] + (ns < 0 ? '†' : '');
  };
  const search = key => key.startsWith('cache');
  let outcome = 'miss', focus = -1;
  for (const [family, label] of Object.entries({repeat:'Nested repeats', states:'State growth', empty:'Empty paths'})) {
    const group = document.createElement('optgroup');
    group.label = label;
    for (const [key, [type, pattern, count]] of Object.entries(cases)) {
      if (type === family) group.append(new Option(pattern + (count ? ' · ' + count + (count === 1 ? ' group' : ' groups') : ''), key));
    }
    select.append(group);
  }
  select.value = 'greedy_tags';

  // Keep both log axes fixed so switching processors never changes the scale.
  function plot(series) {
    const x = n => 65 + (Math.log2(n) - 4) * 43;
    const y = ns => 238 - Math.log10(Math.abs(ns)) * 24;
    let svg = '';
    for (const ns of [1,10,100,1e3,1e4,1e5,1e6,1e7,1e8,1e9]) {
      svg += `<path d="M65 ${y(ns)}H581" stroke="var(--line)"/>
        <text x="56" y="${y(ns)+4}" text-anchor="end">${time(ns).replace('.00 ', ' ')}</text>`;
    }
    for (const n of lengths) {
      if (n !== 24 && n !== 32)
        svg += `<text x="${x(n)}" y="262" text-anchor="middle">${number(n)}</text>`;
    }
    series.forEach((values,i) => {
      const points = values.flatMap((v,j) => typeof v === 'number' ? [[x(lengths[j]), y(v), j]] : []);
      const path = points.map(([a,b]) => a + ',' + b).join(' ');
      const dots = points.map(([a,b,j]) =>
        `<circle cx="${a}" cy="${b}" r="3"><title>${engines[i]} · n = ${number(lengths[j])} · ${time(values[j])}</title></circle>`).join('');
      svg += `<g fill="${colors[i]}" opacity="${focus < 0 || focus === i ? 1 : .12}">
        <polyline points="${path}" fill="none" stroke="${colors[i]}" stroke-width="${i < 2 ? 2.5 : 1.6}"/>${dots}</g>`;
    });
    get('chart').innerHTML = svg;
  }

  function explain(key, series, before, after) {
    const [family] = cases[key];
    let why;
    if (after[3]) {
      why = 'The lazy DFA filled its cache at byte ' + number(after[4]) +
        '. The NFA now resumes from the live states there. We saw one handoff per call, with no repeated evictions.';
    } else if (family === 'states') {
      why = search(key) ? 'A bit per live suffix length tracks possible starts without caching every combination.'
        : 'A full match fixes the suffix position. Checking that window first can reject a miss without reading the prefix.';
    } else if (after[2] < before[2]) {
      why = 'Once the same threads and capture updates repeat, rexc skips the rest of the identical byte run. Mixed inputs may still require per-byte work.';
    } else {
      why = 'A late failure can force a backtracking engine to revisit many ways of splitting the same run. The ordered NFA merges paths at each instruction.';
    }
    const row = (label, i) => `<dt>${label}</dt><dd>${number(before[i])} → ${number(after[i])}</dd>`;
    // Rank only completed calls with the same capture signature.
    const results = series.map((values,i) => ({i, ns:values.at(-1)}));
    const comparable = r => r.ns > 0;
    const ranked = results.filter(comparable).sort((a,b) => a.ns - b.ns);
    const fastest = ranked[0].ns;
    const label = row => {
      if (!comparable(row)) return typeof row.ns === 'number' ? 'groups differ' : row.ns === 'skipped' ? 'skipped' : '';
      return row.ns === fastest ? 'fastest' : (row.ns / fastest).toLocaleString('en-US', {maximumFractionDigits:2}) + '×';
    };
    const items = [...ranked, ...results.filter(r => !comparable(r))].map(r =>
      `<li><span><span class="swatch" style="background:${colors[r.i]}"></span>${engines[r.i]}</span>
        <b>${time(r.ns)}</b><small>${label(r)}</small></li>`).join('');
    get('insight').innerHTML = `<div class="kicker">Engine comparison · n = 65,536</div>
      <ul>${items}</ul><small>Time relative to the fastest equivalent result. Lower is better.</small>`;
    get('diagnostics').innerHTML = `<p>${why}</p>
      <dl><dt>Median time</dt><dd>${time(before[0])} → ${time(after[0])}</dd>
      ${row('Slot copies',1)}${row('Logical bytes',2)}${row('Fallbacks',3)}
      ${before[3] && after[3] ? row('Resume byte',5) : ''}</dl>`;
  }

  function draw() {
    const key = select.value;
    const [family, , count] = cases[key];
    const host = Number(document.body.classList.contains('x86'));
    const [series, before, after] = hosts[host][key][outcome];
    panel.querySelectorAll('[data-case]').forEach(b => b.setAttribute('aria-pressed', cases[b.dataset.case][0] === family));
    panel.querySelectorAll('[data-outcome]').forEach(b => b.setAttribute('aria-pressed', b.dataset.outcome === outcome));
    const subject = family === 'states' ? (key === 'cache_late' ? 'Long uniform prefix, varied tail' : 'Overlapping a/b windows')
      : key.startsWith('equals') ? 'Run of a with or without a central =' : 'Run of a with the required final literal on both outcomes';
    get('note').textContent = [host ? 'x86-64' : 'ARM64', search(key) ? 'Search' : 'Full match',
      count ? 'Capture spans' : 'Boolean', subject, 'n + 2 bytes'].join(' · ');
    plot(series);
    explain(key, series, before, after);
    const heading = lengths.map(n => '<th scope="col">' + number(n) + '</th>').join('');
    const rows = series.map((values,i) => `<tr><th scope="row">${engines[i]}</th>` +
      values.map(v => `<td class="${typeof v === 'number' ? '' : 'muted'}">${time(v)}</td>`).join('') + '</tr>').join('');
    get('values').innerHTML = `<table><thead><tr><th scope="col">Engine / n</th>${heading}</tr></thead><tbody>${rows}</tbody></table>`;
    get('legend').querySelectorAll('button').forEach((b,i) => b.setAttribute('aria-pressed', focus === i));
  }

  engines.forEach((name,i) => {
    const b = document.createElement('button');
    b.innerHTML = `<span class="swatch" style="background:${colors[i]}"></span>${name}`;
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
