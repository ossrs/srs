// Run a Swift helper of this folder, and build it first when needed. Returns its output, or null if it fails.
const fs = require('fs'), path = require('path'), { spawnSync } = require('child_process');

module.exports = (name, args) => {
  const source = path.join(__dirname, name + '.swift'), binary = path.join(__dirname, name);
  if (!fs.existsSync(binary)) spawnSync('swiftc', ['-parse-as-library', '-O', source, '-o', binary], { stdio: ['ignore', 'ignore', 'inherit'] });
  const run = spawnSync(binary, args, { encoding: 'utf8' });
  return run.status === 0 ? run.stdout.trim() : null;
};
