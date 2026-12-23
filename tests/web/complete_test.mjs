// Tests of src/web/assets/complete.js: `node --test tests/web/complete_test.mjs`.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createRequire } from 'node:module';
import { test } from 'node:test';

const { complete, KEYWORDS } = createRequire(import.meta.url)('../../src/web/assets/complete.js');

const column = (name, type, length) => ({ name, type, type_text: length ? `${type}(${length})` : type });
const TABLES = [
  { name: 'students', columns: [column('id', 'INT32'), column('name', 'VARCHAR', 20), column('gpa', 'DOUBLE'), column('active', 'BOOLEAN')] },
  { name: 'courses', columns: [column('id', 'INT32'), column('title', 'CHAR', 30), column('order', 'INT64')] },
];

// '|' marks the cursor.
function at(text) {
  const cursor = text.indexOf('|');
  return complete(text.slice(0, cursor) + text.slice(cursor + 1), cursor, TABLES);
}
const labels = (text) => at(text).items.map((item) => item.label);

function has(text, ...expected) {
  const got = labels(text);
  for (const label of expected) assert.ok(got.includes(label), `${text}: no ${label} in [${got}]`);
}
function lacks(text, ...unexpected) {
  const got = labels(text);
  for (const label of unexpected) assert.ok(!got.includes(label), `${text}: unwanted ${label} in [${got}]`);
}
const none = (text) => assert.deepEqual(labels(text), [], text);

// The text after accepting the suggestion called `label`.
function accept(text, label) {
  const cursor = text.indexOf('|');
  const sql = text.slice(0, cursor) + text.slice(cursor + 1);
  const result = complete(sql, cursor, TABLES);
  const item = result.items.find((i) => i.label === label);
  assert.ok(item, `${text}: no ${label}`);
  return sql.slice(0, result.from) + item.insert + sql.slice(result.to);
}

test('statement start', () => {
  has('|', 'SELECT', 'INSERT INTO', 'UPDATE', 'DELETE FROM', 'CREATE TABLE', 'DROP TABLE', 'BEGIN', 'COMMIT', 'ROLLBACK', 'END');
  assert.deepEqual(labels('sel|'), ['SELECT']);
  has('BEGIN |', 'TRANSACTION');
  has('SELECT * FROM students; |', 'SELECT');
  has('SELECT * FROM students; DEL|', 'DELETE FROM');
});

test('select list', () => {
  has('SELECT |', '*', 'gpa', 'title', 'COUNT(*)', 'SUM(', 'MAX(');
  has('SELECT | FROM students', 'name', 'gpa');
  lacks('SELECT | FROM students', 'title');
  has('SELECT name |', 'FROM', 'AS', ',');
  has('SELECT * |', 'FROM');
  has('SELECT name, | FROM students', 'gpa');
  has('SELECT s.| FROM students s', 'name', '*');
  has('SELECT SUM(| FROM students', 'gpa', 'id');
  lacks('SELECT SUM(| FROM students', 'name', 'COUNT(');
  has('SELECT COUNT(| FROM students', '*', 'name');
  lacks('SELECT |', 'DISTINCT'); // parses, but cannot be executed
  has('SELECT DISTINCT |', 'gpa');
});

test('tables', () => {
  for (const text of ['SELECT * FROM |', 'SELECT * FROM students, |', 'SELECT * FROM students JOIN |',
    'UPDATE |', 'DELETE FROM |', 'DROP TABLE |', 'INSERT INTO |', 'DROP TABLE IF EXISTS |']) {
    has(text, 'students', 'courses');
  }
  assert.deepEqual(labels('select * from stu|'), ['students']);
  has('DROP TABLE |', 'IF EXISTS');
});

test('after a table', () => {
  has('SELECT * FROM students |', 'WHERE', 'GROUP BY', 'JOIN', 'INNER JOIN', 'CROSS JOIN', 'AS', ',');
  assert.equal(labels('SELECT * FROM students |')[0], 'WHERE');
  lacks('SELECT * FROM students |', 'HAVING');
  has('SELECT COUNT(*) FROM students |', 'HAVING');
  has('SELECT * FROM students INNER |', 'JOIN');
  has('SELECT * FROM students JOIN courses |', 'ON');
  lacks('SELECT * FROM students JOIN courses |', 'WHERE');
});

test('conditions follow types', () => {
  has('SELECT * FROM students WHERE |', 'id', 'name', 'active', 'TRUE', 'NOT');
  lacks('SELECT * FROM students WHERE |', 'COUNT(*)', 'title');
  has('SELECT * FROM students WHERE id |', '=', '<', '+');
  lacks('SELECT * FROM students WHERE id |', 'AND', 'GROUP BY');
  lacks('SELECT * FROM students WHERE name |', '+');
  has('SELECT * FROM students WHERE id > |', 'id', 'gpa');
  lacks('SELECT * FROM students WHERE id > |', 'name', 'TRUE', 'NOT');
  assert.deepEqual(labels('SELECT * FROM students WHERE name = |'), ['name']);
  has('SELECT * FROM students WHERE id > 1 |', 'AND', 'OR', 'GROUP BY');
  lacks('SELECT * FROM students WHERE id > 1 |', '=', '<');
  has('SELECT * FROM students WHERE active |', 'AND', '=');
  lacks('SELECT * FROM students WHERE active |', '<', '+');
  has('SELECT * FROM students WHERE (id = 1 |', ')', 'OR');
});

test('only what the binder would take', () => {
  lacks('SELECT * FROM students WHERE name = |', 'active');
  lacks('SELECT * FROM students WHERE active = |', 'name', 'id');
  lacks('SELECT * FROM students WHERE active AND name |', 'AND', 'GROUP BY');
  lacks('SELECT * FROM students WHERE NOT gpa |', 'AND', 'GROUP BY');
  lacks('UPDATE students SET id = 1 |', '=', 'AND');
  lacks('UPDATE students SET id = |', 'gpa');
  has('UPDATE students SET active = id |', '=', '<');
  lacks('UPDATE students SET active = id |', 'WHERE');
  lacks('SELECT SUM(id | FROM students', '=');
  lacks('SELECT name |', '+'); // every column called name is text
});

test('tables in FROM', () => {
  assert.equal(labels('SELECT title FROM |')[0], 'courses');
  assert.equal(accept('SELECT * FROM students, stu|', 'students'), 'SELECT * FROM students, students AS students_2');
});

test('joins qualify ambiguous columns and limit ON to tables joined so far', () => {
  has('SELECT * FROM students s JOIN courses c ON |', 's.id', 'c.id', 'name', 'title');
  lacks('SELECT * FROM students s JOIN courses c ON | JOIN students t ON TRUE', 't.id');
  has('SELECT * FROM students s JOIN courses c ON c.|', 'title', 'order');
  assert.equal(accept('SELECT * FROM students s JOIN courses c ON c.or|', 'order'),
    'SELECT * FROM students s JOIN courses c ON c."order"');
});

test('group by and having', () => {
  has('SELECT name FROM students GROUP |', 'BY');
  has('SELECT name FROM students GROUP BY |', 'name', 'gpa');
  has('SELECT name FROM students GROUP BY name |', 'HAVING', ',');
  has('SELECT name FROM students GROUP BY name HAVING |', 'name', 'COUNT(*)');
  lacks('SELECT name FROM students GROUP BY name HAVING |', 'gpa');
  lacks('SELECT | FROM students GROUP BY name', 'gpa');
});

test('insert', () => {
  has('INSERT |', 'INTO');
  has('INSERT INTO students |', 'VALUES');
  has('INSERT INTO students VALUES |', '(');
  assert.match(at('INSERT INTO students VALUES (|').hint, /id INT32 · value 1 of 4/);
  assert.match(at('INSERT INTO students VALUES (1, |').hint, /name VARCHAR\(20\)/);
  lacks('INSERT INTO students VALUES (|', 'id', 'name');
  has('INSERT INTO students VALUES (1, \'a\', 2.0, |', 'TRUE', 'FALSE');
  has('INSERT INTO students VALUES (1 |', ',');
  lacks('INSERT INTO students VALUES (1 |', ')');
  has('INSERT INTO students VALUES (1, \'a\', 2.0, TRUE |', ')');
});

test('update and delete', () => {
  has('UPDATE students |', 'SET');
  has('UPDATE students SET |', 'name', 'gpa');
  has('UPDATE students SET gpa |', '=');
  has('UPDATE students SET gpa = |', 'gpa', 'id');
  lacks('UPDATE students SET gpa = |', 'name', 'COUNT(*)');
  lacks('UPDATE students SET gpa = 1, |', 'gpa');
  has('UPDATE students SET gpa = 1 |', 'WHERE', ',');
  has('DELETE |', 'FROM');
  has('DELETE FROM students |', 'WHERE');
  has('DELETE FROM students WHERE |', 'name');
});

test('create table', () => {
  has('CREATE |', 'TABLE');
  has('CREATE TABLE |', 'IF NOT EXISTS');
  none('CREATE TABLE t|');
  none('CREATE TABLE t (|');
  has('CREATE TABLE t (a |', 'INT', 'BIGINT', 'DOUBLE', 'BOOLEAN', 'VARCHAR(n)', 'CHAR(n)');
  assert.equal(accept('CREATE TABLE t (a varc|', 'VARCHAR(n)'), 'CREATE TABLE t (a varchar(');
  has('CREATE TABLE t (a INT |', ',', ')');
});

test('nothing inside strings, comments, quoted names or after unsupported text', () => {
  none("SELECT * FROM students WHERE name = 'ab|");
  none("SELECT * FROM students WHERE name = 'a|b'");
  none('SELECT * -- |');
  none('SELECT * /* | */');
  none('SELECT * FROM "stu|');
  none('SELECT * FROM students ORDER |');
  none('SELECT * FROM students LEFT |');
  has('SELECT * FROM students /* c */ |', 'WHERE');
  has("SELECT * FROM students WHERE name = ';' |", 'AND');
});

test('insertion spacing and case', () => {
  assert.equal(accept('SELECT * FROM students WH|', 'WHERE'), 'SELECT * FROM students WHERE ');
  assert.equal(accept('select * from students wh|', 'WHERE'), 'select * from students where ');
  assert.equal(accept('SELECT *|', 'FROM'), 'SELECT * FROM ');
  assert.equal(accept('SELECT * FROM students WHERE id |', '='), 'SELECT * FROM students WHERE id = ');
  assert.equal(accept('SELECT na| FROM students', 'name'), 'SELECT name FROM students');
  // A finished word is left alone.
  none('SELECT * FROM students|');
});

// Words the parser reserves only to reject them.
const UNSUPPORTED = /\b(ORDER BY|LIMIT|OFFSET|LEFT|RIGHT|FULL|OUTER|UNION|IS|IN|LIKE|BETWEEN|NULL)\b/i;

test('never suggests unsupported syntax', () => {
  const statements = [
    'SELECT DISTINCT s.name AS n, COUNT(*) FROM students AS s INNER JOIN courses c ON s.id = c.id CROSS JOIN courses d WHERE NOT s.gpa < -1 AND s.active GROUP BY s.name HAVING COUNT(*) > 1 ;',
    'UPDATE students SET gpa = gpa * 2, name = \'x\' WHERE id <> 1 OR active = FALSE',
    'INSERT INTO students VALUES (1, \'a\', 1.5, TRUE), (2, \'b\', 2.5, FALSE)',
    'CREATE TABLE IF NOT EXISTS t (a INT, b VARCHAR(5))',
    'DELETE FROM students WHERE id >= 3',
  ];
  for (const sql of statements) {
    for (let cursor = 0; cursor <= sql.length; cursor++) {
      for (const item of complete(sql.slice(0, cursor), cursor, TABLES).items) {
        if (item.kind !== 'column') assert.doesNotMatch(item.label, UNSUPPORTED, sql.slice(0, cursor));
      }
    }
  }
});

test('reserved words match token.cpp', () => {
  const source = readFileSync(new URL('../../src/parser/src/token.cpp', import.meta.url), 'utf8');
  const reserved = [...source.matchAll(/\{Keyword::\w+,\s*"(\w+)"\}/g)].map((m) => m[1]);
  assert.deepEqual([...KEYWORDS].sort(), reserved.sort());
});
