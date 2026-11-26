import { test } from 'node:test';
import assert from 'node:assert/strict';
import { hostnameError, hostnameStored } from '../../js/settings/name.js';

test('a hostname is letters, digits, and hyphens', () => {
  assert.equal(hostnameError('btgw-2'), '');
  assert.equal(hostnameError('BTGW-2'), '');
  assert.equal(hostnameError('btgw_2'), 'Use letters, digits, and hyphens.');
  assert.equal(hostnameError('-no'), 'Use letters, digits, and hyphens.');
  assert.equal(hostnameError(''), 'Enter a name.');
  assert.equal(hostnameError('   '), 'Enter a name.');
  assert.equal(hostnameError('a'.repeat(64)), 'Use letters, digits, and hyphens.');
});

test('a missing file is the built-in name', () => {
  assert.equal(hostnameStored('default'), 'Built-in default');
  assert.equal(hostnameStored('file'), 'cfg/hostname.json');
  assert.equal(hostnameStored(undefined), 'Built-in default');
});
