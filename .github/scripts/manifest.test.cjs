const assert = require('node:assert/strict');
const { mkdtemp, writeFile, rm } = require('node:fs/promises');
const { tmpdir } = require('node:os');
const { join } = require('node:path');
const test = require('node:test');
const { readManifest, expectedArtifacts, contentType } = require('./release.cjs');
const manifest = { schemaVersion: 1, platforms: ['macos-arm64', 'macos-x86_64', 'windows-x64'] };

test('only absent tagged manifest uses the legacy pair of DMGs', async t => {
    const directory = await mkdtemp(join(tmpdir(), 'mediaview-manifest-'));
    t.after(() => rm(directory, { recursive: true, force: true }));
    assert.equal(await readManifest(directory), null);
    assert.equal(expectedArtifacts('1.2.3', null).length, 2);
    for (const invalid of ['null', '{}', '{', JSON.stringify({ ...manifest, schemaVersion: 2 }),
        JSON.stringify({ ...manifest, platforms: ['macos-arm64', 'macos-x86_64'] })]) {
        await writeFile(join(directory, 'release-manifest.json'), invalid);
        await assert.rejects(readManifest(directory));
    }
    await writeFile(join(directory, 'release-manifest.json'), JSON.stringify(manifest));
    assert.deepEqual(await readManifest(directory), manifest);
});

test('new releases require two DMGs and both Windows distributions', () => {
    assert.deepEqual(expectedArtifacts('2.3.4', manifest), [
        'MediaView-2.3.4-arm64.dmg', 'MediaView-2.3.4-x86_64.dmg',
        'MediaView-2.3.4-windows-x64.zip', 'MediaView-2.3.4-windows-x64-setup.exe'
    ]);
    assert.equal(contentType('app.zip'), 'application/zip');
    assert.equal(contentType('app.exe'), 'application/vnd.microsoft.portable-executable');
});
