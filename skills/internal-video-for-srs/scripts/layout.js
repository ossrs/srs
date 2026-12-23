// HTML blocks for the stage. Elements with class "in" are hidden until demo.reveal() shows them.

// kind: term, video, image or web.
exports.pane = (kind, id, title, note = '') => {
  const body = { term: '<div class="body"></div>', video: '<video></video>', image: '<img>', web: '<iframe></iframe>' }[kind];
  return `<div class="pane ${kind}" id="${id}"><div class="bar"><span>${title}</span><span class="note" id="${id}-note">${note}</span></div>${body}</div>`;
};

exports.card = (id, title, rows) =>
  `<div class="pane" id="${id}"><div class="bar">${title}</div><div class="rows">` +
  rows.map(([k, v]) => `<b>${k}</b><span>${v}</span>`).join('') + '</div></div>';

exports.slide = (title, body) => `<div class="slide"><h2>${title}</h2>${body}</div>`;

exports.list = items => '<div class="list">' +
  items.map(([text, small], i) => `<div class="in" data-in="${i + 1}">${text}<small>${small}</small></div>`).join('') + '</div>';

exports.table = (head, rows) => `<table><tr>${head.map(h => `<th>${h}</th>`).join('')}</tr>` +
  rows.map(r => `<tr>${r.map(c => `<td>${c}</td>`).join('')}</tr>`).join('') + '</table>';

// The free space at the right is for the large camera circle.
exports.cover = (title, text) =>
  `<div class="cover"><div class="badge"><img src="/logo.png"></div><h2>${title}</h2><p>${text}</p></div>`;
