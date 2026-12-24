// The recording to use for each step of a chapter: the last saved one.
// A take is a WebM file and a JSON file with its marks. It holds one step, or several steps one after the other.
const fs = require('fs'), path = require('path');

module.exports = (dir, id, count) => {
  const steps = Array(count).fill(null);
  for (const file of fs.readdirSync(dir).filter(f => f.startsWith(id + '-') && f.endsWith('.json')).sort()) {
    const { marks, end } = JSON.parse(fs.readFileSync(path.join(dir, file)));
    marks.forEach((mark, i) => {
      const next = i + 1 < marks.length ? marks[i + 1].t : end;
      steps[mark.step ?? mark.beat] = { name: file.replace('.json', ''), t: mark.t, length: next - mark.t, end };
    });
  }
  return steps;
};
