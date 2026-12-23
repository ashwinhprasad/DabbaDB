// SQL autocomplete for the Query page.
//
// The engine, complete(), knows the dialect of src/parser: it walks the statement up to
// the cursor the way parser.cpp does, and whatever the parser would look for at the point
// where the text runs out is what gets suggested. A change to the grammar there has to be
// made here too. It also follows the binder's main rules (types, aggregates, which tables
// are in scope), so that accepting a suggestion leads to a statement that runs.
//
// attachAutocomplete() is the dropdown that shows the engine's answer under a textarea.
'use strict';

(() => {

/* ── lexer (mirrors lexer.cpp) ───────────────────────────── */

// Every reserved word of token.cpp, including those the parser only rejects.
const KEYWORDS = new Set(('BEGIN TRANSACTION COMMIT END ROLLBACK SELECT DISTINCT FROM WHERE AS JOIN INNER ' +
  'CROSS ON INSERT INTO VALUES UPDATE SET DELETE CREATE TABLE DROP IF NOT EXISTS AND OR TRUE FALSE NULL ' +
  'GROUP ORDER BY LIMIT OFFSET HAVING LEFT RIGHT FULL OUTER UNION IS IN LIKE BETWEEN').split(' '));

// {type: 'word'|'name'|'number'|'string'|'sym'|'comment', text, start, end, open}
// `open` marks a token that would swallow whatever is typed right after it.
function tokenize(sql) {
  const tokens = [];
  const pattern = /(\s+)|(--[^\n]*)|(\/\*[\s\S]*?(?:\*\/|$))|('(?:[^']|'')*'?)|("(?:[^"]|"")*"?)|((?:\d+(?:\.\d+)?|\.\d+)(?:[eE][+-]?\d+)?)|([A-Za-z_]\w*)|(<=|>=|<>|!=|[\s\S])/g;
  let match;
  while ((match = pattern.exec(sql)) !== null) {
    const [text, space, line, block, string, quoted, number, word] = match;
    if (space) continue;
    const token = { type: 'sym', text, start: match.index, end: match.index + text.length, open: false };
    if (line) { token.type = 'comment'; token.open = true; }
    else if (block) { token.type = 'comment'; token.open = !(text.length >= 4 && text.endsWith('*/')); }
    else if (string) { token.type = 'string'; token.open = !closed(text, "'"); }
    else if (quoted) {
      token.type = 'name';
      token.open = !closed(text, '"');
      token.text = text.slice(1, token.open ? undefined : -1).replace(/""/g, '"');
    } else if (number) token.type = 'number';
    else if (word) token.type = 'word';
    tokens.push(token);
  }
  return tokens;
}

// An odd run of quotes at the end closes the literal; an even one is all escapes.
function closed(text, quote) {
  let run = 0;
  while (run < text.length - 1 && text[text.length - 1 - run] === quote) run++;
  return run % 2 === 1;
}

const isKeyword = (token) => !!token && token.type === 'word' && KEYWORDS.has(token.text.toUpperCase());
const isWord = (token, word) => !!token && token.type === 'word' && token.text.toUpperCase() === word;
const isName = (token) => !!token && (token.type === 'name' || (token.type === 'word' && !isKeyword(token)));
const isSym = (token, sym) => !!token && token.type === 'sym' && token.text === sym;

/* ── catalog helpers ─────────────────────────────────────── */

const CATEGORY = { INT32: 'numeric', INT64: 'numeric', DOUBLE: 'numeric', CHAR: 'string', VARCHAR: 'string', BOOLEAN: 'boolean' };

// binder.cpp: an integer column does not take a wider type.
const STORABLE = { INT32: ['INT32'], INT64: ['INT32', 'INT64'] };

// A table or column name as it has to be written in SQL.
function quoteName(name) {
  return /^[A-Za-z_]\w*$/.test(name) && !KEYWORDS.has(name.toUpperCase()) ? name : '"' + name.replace(/"/g, '""') + '"';
}

// The tables a statement names, read from all of it, including what follows the cursor.
function scanScope(tokens, tables) {
  const scope = [];
  const add = (i) => {
    if (!isName(tokens[i])) return;
    const table = tables.find((t) => t.name === tokens[i].text);
    if (!table) return;
    const aliasAt = isWord(tokens[i + 1], 'AS') ? i + 2 : i + 1;
    scope.push({ table, qualifier: isName(tokens[aliasAt]) ? tokens[aliasAt].text : table.name });
  };
  let depth = 0;
  let inFrom = false;
  tokens.forEach((token, i) => {
    if (isSym(token, '(')) depth++;
    else if (isSym(token, ')')) depth--;
    else if (isWord(token, 'FROM') || isWord(token, 'JOIN')) { inFrom = true; add(i + 1); }
    else if (i === 0 && isWord(token, 'UPDATE')) add(i + 1);
    else if (['WHERE', 'GROUP', 'HAVING'].some((w) => isWord(token, w))) inFrom = false;
    else if (inFrom && depth === 0 && isSym(token, ',')) add(i + 1);
  });
  return scope;
}

// Column names listed after GROUP BY, or null when the statement has no GROUP BY.
function scanGroupKeys(tokens) {
  const start = tokens.findIndex((t, i) => isWord(t, 'GROUP') && isWord(tokens[i + 1], 'BY'));
  if (start < 0) return null;
  const keys = new Set();
  for (let i = start + 2; i < tokens.length && !isWord(tokens[i], 'HAVING'); i++) {
    if (isName(tokens[i])) keys.add(tokens[i].text);
  }
  return keys.size ? keys : null;
}

/* ── walker (mirrors parser.cpp) ─────────────────────────── */

class Stop {}

// Order in the dropdown, lowest first.
const RANK = { column: 0, table: 0, value: 1, keyword: 2, type: 2, function: 3, operator: 4, punct: 5 };

class Walker {
  constructor(tokens, statement, tables) {
    this.tokens = tokens; // the statement up to the cursor
    this.i = 0;
    this.tables = tables;
    this.names = new Set(statement.filter(isName).map((t) => t.text));
    this.scope = scanScope(statement, tables);
    this.groupKeys = scanGroupKeys(statement);
    this.hasAggregate = statement.some((t, i) => isSym(statement[i + 1], '(') &&
      /^(count|sum|min|max|avg)$/i.test(t.text));
    this.items = [];
    this.hint = '';
  }

  get atEnd() { return this.i >= this.tokens.length; }
  peek(ahead = 0) { return this.tokens[this.i + ahead]; }

  add(kind, label, extra) {
    if (this.items.some((item) => item.label === label)) return;
    this.items.push({ kind, label, insert: label, detail: '', ...extra });
  }

  // Optional keyword: consumed if written, offered if the text ends here.
  kw(word, label = word, extra) {
    if (this.atEnd) { if (label) this.add('keyword', label, extra); return false; }
    if (!isWord(this.peek(), word)) return false;
    this.i++;
    return true;
  }

  sym(sym, offer = false, kind = 'punct') {
    if (this.atEnd) { if (offer) this.add(kind, sym); return false; }
    if (!isSym(this.peek(), sym)) return false;
    this.i++;
    return true;
  }

  need(ok) { if (!ok) throw new Stop(); }

  /* — suggestions that come from the catalog — */

  // used: the FROM clause so far. A table named twice needs an alias to be bound.
  offerTables(used = []) {
    const holds = (t) => t.columns.filter((c) => this.names.has(c.name)).length;
    for (const t of [...this.tables].sort((a, b) => holds(b) - holds(a))) {
      let insert = quoteName(t.name);
      if (used.some((e) => e.qualifier === t.name)) {
        let n = 2;
        while (used.some((e) => e.qualifier === t.name + '_' + n)) n++;
        insert += ' AS ' + quoteName(t.name + '_' + n);
      }
      this.add('table', t.name, { insert, detail: t.columns.map((c) => c.name).join(', ') });
    }
  }

  // Columns of the tables in scope. ctx: {scope, want, keys}
  offerColumns(ctx, qualifier) {
    let scope = ctx.scope;
    const known = scope.length > 0;
    // Nothing named yet (`SELECT |`): every column there is, unqualified.
    if (!known) scope = this.tables.map((table) => ({ table, qualifier: table.name }));
    if (qualifier !== undefined) scope = scope.filter((e) => e.qualifier === qualifier);
    const count = {};
    for (const e of scope) for (const c of e.table.columns) count[c.name] = (count[c.name] || 0) + 1;
    for (const e of scope) {
      for (const c of e.table.columns) {
        if ((ctx.want === 'numeric' || ctx.want === 'string' || (ctx.exact && ctx.want)) && CATEGORY[c.type] !== ctx.want) continue;
        if (ctx.keys && !ctx.keys.has(c.name)) continue;
        if (ctx.types && !ctx.types.includes(c.type)) continue;
        const qualify = known && qualifier === undefined && count[c.name] > 1;
        const label = (qualify ? e.qualifier + '.' : '') + c.name;
        this.add('column', label, {
          insert: (qualify ? quoteName(e.qualifier) + '.' : '') + quoteName(c.name),
          match: c.name,
          detail: c.type_text + (count[c.name] > 1 && !qualify ? '' : ' · ' + e.table.name),
        });
      }
    }
  }

  columnType(ctx, qualifier, name) {
    const scope = ctx.scope.length ? ctx.scope : this.scope;
    for (const e of scope) {
      if (qualifier !== null && e.qualifier !== qualifier) continue;
      const column = e.table.columns.find((c) => c.name === name);
      if (column) return CATEGORY[column.type];
    }
    if (scope.length) return null;
    // No FROM yet: certain only if every column of that name is of one kind.
    const kinds = new Set(this.tables.flatMap((t) => t.columns).filter((c) => c.name === name).map((c) => CATEGORY[c.type]));
    return kinds.size === 1 ? [...kinds][0] : null;
  }

  /* — statements — */

  statement() {
    if (this.kw('SELECT')) this.select();
    else if (this.kw('INSERT', 'INSERT INTO')) this.insert();
    else if (this.kw('UPDATE')) this.update();
    else if (this.kw('DELETE', 'DELETE FROM')) this.deleteFrom();
    else if (this.kw('CREATE', 'CREATE TABLE')) this.createTable();
    else if (this.kw('DROP', 'DROP TABLE')) this.dropTable();
    else if (['BEGIN', 'COMMIT', 'ROLLBACK', 'END'].some((word) => this.kw(word))) this.kw('TRANSACTION');
  }

  select() {
    this.kw('DISTINCT', null); // parses, but the engine cannot run it yet: never offered
    const items = { scope: this.scope, aggregates: true, star: true, keys: this.groupKeys };
    do this.selectItem(items); while (this.sym(',', true));
    this.need(this.kw('FROM'));

    const from = [];
    const tableReference = () => {
      if (this.atEnd) { this.offerTables(from); throw new Stop(); }
      this.need(isName(this.peek()));
      const name = this.tokens[this.i++].text;
      let alias = name;
      if (this.kw('AS', null)) { this.need(isName(this.peek())); alias = this.tokens[this.i++].text; }
      else if (isName(this.peek())) alias = this.tokens[this.i++].text;
      else if (this.atEnd) this.add('keyword', 'AS');
      const table = this.tables.find((t) => t.name === name);
      if (table) from.push({ table, qualifier: alias });
    };

    tableReference();
    for (;;) {
      let inner = false;
      if (this.sym(',', true)) { /* cross join */ }
      else if (this.kw('CROSS', 'CROSS JOIN')) this.need(this.kw('JOIN'));
      else if (this.kw('INNER', 'INNER JOIN')) { this.need(this.kw('JOIN')); inner = true; }
      else if (this.kw('JOIN')) inner = true;
      else break;
      tableReference();
      if (inner) {
        this.need(this.kw('ON'));
        this.condition({ scope: from.slice() });
      }
    }

    if (this.kw('WHERE')) this.condition({ scope: from });
    if (this.kw('GROUP', 'GROUP BY')) {
      this.need(this.kw('BY'));
      do this.expression({ scope: from }); while (this.sym(',', true));
    }
    // HAVING without grouping parses, but the select list could then not be bound.
    const grouped = this.groupKeys || this.hasAggregate;
    if (this.kw('HAVING', grouped ? 'HAVING' : null)) {
      this.condition({ scope: from, aggregates: true, keys: this.groupKeys || new Set() });
    }
  }

  selectItem(ctx) {
    if (this.atEnd) {
      this.add('value', '*', { detail: 'all columns' });
      if (ctx.scope.length > 1) {
        for (const e of ctx.scope) this.add('value', e.qualifier + '.*', { insert: quoteName(e.qualifier) + '.*', match: e.qualifier });
      }
    }
    if (this.sym('*')) return;
    if (isName(this.peek()) && isSym(this.peek(1), '.') && isSym(this.peek(2), '*')) { this.i += 3; return; }
    this.expression(ctx);
    if (this.kw('AS')) { this.need(isName(this.peek())); this.i++; }
    else if (isName(this.peek())) this.i++;
  }

  insert() {
    this.need(this.kw('INTO'));
    const table = this.tableName();
    this.need(this.kw('VALUES'));
    const columns = table ? table.columns : [];
    do {
      this.need(this.sym('(', true));
      let n = 0;
      do {
        const column = columns[n++];
        this.expression({
          scope: [], noColumns: true,
          want: column && CATEGORY[column.type],
          hint: column && column.name + ' ' + column.type_text + ' · value ' + n + ' of ' + columns.length,
        });
      } while (this.sym(',', !table || n < columns.length));
      this.need(this.sym(')', !table || n >= columns.length));
    } while (this.sym(',', true));
  }

  update() {
    const table = this.tableName();
    this.need(this.kw('SET'));
    const scope = table ? [{ table, qualifier: table.name }] : [];
    const assigned = new Set();
    do {
      if (this.atEnd) {
        for (const c of table ? table.columns : []) {
          if (!assigned.has(c.name)) this.add('column', c.name, { insert: quoteName(c.name), detail: c.type_text });
        }
        throw new Stop();
      }
      this.need(isName(this.peek()));
      const name = this.tokens[this.i++].text;
      assigned.add(name);
      this.need(this.sym('=', true, 'operator'));
      const target = table && table.columns.find((c) => c.name === name);
      const value = { scope, want: target && CATEGORY[target.type], types: target && STORABLE[target.type] };
      const type = this.expression(value);
      if (value.want === 'boolean') this.requireBoolean(type);
    } while (this.sym(',', !table || assigned.size < table.columns.length));
    if (this.kw('WHERE')) this.condition({ scope });
  }

  deleteFrom() {
    this.need(this.kw('FROM'));
    const table = this.tableName();
    if (this.kw('WHERE')) this.condition({ scope: table ? [{ table, qualifier: table.name }] : [] });
  }

  // An existing table's name; returns its catalog entry, if there is one.
  tableName() {
    if (this.atEnd) { this.offerTables(); throw new Stop(); }
    this.need(isName(this.peek()));
    const name = this.tokens[this.i++].text;
    return this.tables.find((t) => t.name === name);
  }

  createTable() {
    this.need(this.kw('TABLE'));
    if (this.kw('IF', 'IF NOT EXISTS')) { this.need(this.kw('NOT')); this.need(this.kw('EXISTS')); }
    this.newName('new table name');
    this.need(this.sym('(', true));
    do {
      this.newName('new column name');
      if (this.atEnd) {
        for (const type of ['INT', 'BIGINT', 'DOUBLE', 'BOOLEAN']) this.add('type', type);
        this.add('type', 'VARCHAR(n)', { insert: 'VARCHAR(' });
        this.add('type', 'CHAR(n)', { insert: 'CHAR(' });
        throw new Stop();
      }
      this.need(this.peek().type === 'word');
      const type = this.tokens[this.i++].text.toUpperCase();
      if (type === 'CHAR' || type === 'VARCHAR') {
        this.need(this.sym('(', true));
        if (this.atEnd) { this.hint = 'maximum length, e.g. 32'; throw new Stop(); }
        this.need(this.peek().type === 'number');
        this.i++;
        this.need(this.sym(')', true));
      }
    } while (this.sym(',', true));
    this.sym(')', true);
  }

  newName(hint) {
    if (this.atEnd) { this.hint = hint; throw new Stop(); }
    this.need(isName(this.peek()));
    this.i++;
  }

  dropTable() {
    this.need(this.kw('TABLE'));
    if (this.kw('IF', 'IF EXISTS')) this.need(this.kw('EXISTS'));
    this.tableName();
  }

  /* — expressions. ctx: {scope, want, aggregates, noColumns, keys, star, hint} — */
  // Each level returns the value's category, or null when it cannot be told.

  // A WHERE / ON / HAVING: the statement may only go on once it is a boolean.
  condition(ctx) {
    this.requireBoolean(this.expression(ctx));
  }

  // Where only a boolean will do and the text ends on something else, all that can
  // follow is an operator that makes it one.
  requireBoolean(type) {
    if (this.atEnd && type && type !== 'boolean') {
      this.items = this.items.filter((item) => item.kind === 'operator');
      throw new Stop();
    }
  }

  expression(ctx) {
    let type = this.andExpression(ctx);
    while (this.kw('OR', type === 'boolean' || !type ? 'OR' : null)) {
      this.requireBoolean(this.andExpression(ctx));
      type = 'boolean';
    }
    return type;
  }

  andExpression(ctx) {
    let type = this.notExpression(ctx);
    while (this.kw('AND', type === 'boolean' || !type ? 'AND' : null)) {
      this.requireBoolean(this.notExpression(ctx));
      type = 'boolean';
    }
    return type;
  }

  notExpression(ctx) {
    const offer = !ctx.want || ctx.want === 'boolean';
    ctx = { ...ctx, exact: false };
    if (this.kw('NOT', offer ? 'NOT' : null)) {
      this.requireBoolean(this.notExpression(ctx));
      return 'boolean';
    }
    return this.comparison(ctx);
  }

  comparison(ctx) {
    const left = this.additive(ctx);
    const operators = left === 'boolean' ? ['=', '<>'] : ['=', '<>', '<', '<=', '>', '>='];
    // No comparing where a number or a text is called for (SET, SUM).
    const value = ctx.want === 'numeric' || ctx.want === 'string';
    if (this.atEnd && !value) operators.forEach((op) => this.add('operator', op));
    const op = this.peek();
    if (!op || !['=', '<>', '!=', '<', '<=', '>', '>='].includes(op.text)) return left;
    this.i++;
    this.additive({ ...ctx, want: left, exact: true, types: null, star: false });
    return 'boolean';
  }

  additive(ctx) {
    let type = this.multiplicative(ctx);
    const numeric = () => type === 'numeric' || !type;
    while (this.sym('+', numeric(), 'operator') || this.sym('-', numeric(), 'operator')) {
      this.multiplicative({ ...ctx, want: 'numeric', star: false });
      type = 'numeric';
    }
    return type;
  }

  multiplicative(ctx) {
    let type = this.unaryMinus(ctx);
    const numeric = () => type === 'numeric' || !type;
    while (this.sym('*', numeric(), 'operator') || this.sym('/', numeric(), 'operator')) {
      this.unaryMinus({ ...ctx, want: 'numeric', star: false });
      type = 'numeric';
    }
    return type;
  }

  unaryMinus(ctx) {
    if (!this.sym('-')) return this.primary(ctx);
    this.unaryMinus({ ...ctx, want: 'numeric', star: false });
    return 'numeric';
  }

  primary(ctx) {
    const token = this.peek();
    if (!token) { this.offerOperand(ctx); throw new Stop(); }
    if (token.type === 'number') { this.i++; return 'numeric'; }
    if (token.type === 'string') { this.i++; return 'string'; }
    if (isWord(token, 'TRUE') || isWord(token, 'FALSE')) { this.i++; return 'boolean'; }
    if (this.sym('(')) {
      const type = this.expression({ ...ctx, star: false });
      this.need(this.sym(')', true));
      return type;
    }
    this.need(isName(token));
    this.i++;
    if (this.sym('(')) return this.call(ctx, token.text.toUpperCase());
    if (!this.sym('.')) return this.columnType(ctx, null, token.text);
    if (this.atEnd) {
      this.offerColumns(ctx, token.text);
      if (ctx.star) this.add('value', '*', { detail: 'all columns' });
      throw new Stop();
    }
    this.need(isName(this.peek()));
    return this.columnType(ctx, token.text, this.tokens[this.i++].text);
  }

  // After `name(`.
  call(ctx, name) {
    let type = 'numeric';
    if (name === 'COUNT' && this.atEnd) this.add('value', '*', { detail: 'count rows' });
    if (!(name === 'COUNT' && this.sym('*'))) {
      const want = name === 'SUM' || name === 'AVG' ? 'numeric' : null;
      const arg = this.expression({ scope: ctx.scope, want });
      if (name === 'MIN' || name === 'MAX') type = arg;
    }
    this.need(this.sym(')', true));
    return type;
  }

  offerOperand(ctx) {
    if (ctx.hint) this.hint = ctx.hint;
    else if (ctx.want === 'string') this.hint = "a 'text' value";
    else if (ctx.want === 'numeric') this.hint = 'a number';
    if (!ctx.want || ctx.want === 'boolean') {
      this.add('value', 'TRUE');
      this.add('value', 'FALSE');
    }
    if (ctx.noColumns) return;
    this.offerColumns(ctx);
    if (!ctx.aggregates || ctx.want === 'boolean') return;
    if (ctx.want !== 'string') {
      this.add('function', 'COUNT(*)', { detail: 'count rows' });
      this.add('function', 'COUNT(', { detail: 'count values' });
      this.add('function', 'SUM(', { detail: 'total' });
      this.add('function', 'AVG(', { detail: 'average' });
    }
    this.add('function', 'MIN(', { detail: 'smallest' });
    this.add('function', 'MAX(', { detail: 'largest' });
  }
}

/* ── complete() ──────────────────────────────────────────── */

// What to offer at `cursor` in `sql`, given the catalog's tables
// ([{name, columns: [{name, type, type_text}]}]).
//
// Returns {from, to, items: [{kind, label, insert, detail}], hint}: accepting an item
// replaces sql[from, to) with its `insert`.
function complete(sql, cursor, tables) {
  const all = tokenize(sql);
  const nothing = { from: cursor, to: cursor, items: [], hint: '' };
  // Inside a string, a comment or a quoted name there is nothing to suggest.
  if (all.some((t) => ['string', 'comment', 'name'].includes(t.type) &&
      cursor > t.start && (cursor < t.end || (cursor === t.end && t.open)))) return nothing;

  // The word being typed, which the suggestion replaces.
  const word = all.find((t) => (t.type === 'word' || t.type === 'number') && t.start < cursor && cursor <= t.end);
  const from = word ? word.start : cursor;
  const to = word ? word.end : cursor;
  const prefix = sql.slice(from, cursor);

  const tokens = all.filter((t) => t.type !== 'comment');
  let first = 0;
  let last = tokens.length;
  tokens.forEach((t, i) => {
    if (!isSym(t, ';')) return;
    if (t.end <= from) first = Math.max(first, i + 1);
    else if (t.start >= cursor) last = Math.min(last, i);
  });
  const statement = tokens.slice(first, last);
  const before = statement.filter((t) => t.end <= from);

  const walker = new Walker(before, statement.filter((t) => t !== word), tables || []);
  try {
    walker.statement();
  } catch (e) {
    if (!(e instanceof Stop)) throw e;
  }
  // Text the parser would not take: offer nothing rather than guess.
  if (!walker.atEnd) return nothing;

  const lower = prefix.toLowerCase();
  let items = walker.items.filter((item) => !lower ||
    item.label.toLowerCase().startsWith(lower) || (item.match || '').toLowerCase().startsWith(lower));
  // The word is already complete: keep Tab from turning it into something longer.
  if (items.some((item) => (item.kind === 'column' || item.kind === 'table')
      ? (item.match || item.label) === prefix : item.label.toLowerCase() === lower)) {
    items = [];
    walker.hint = '';
  }
  // Tab takes the first row, so filtering comes before joining, and AS (rarely what comes
  // next) goes after the clauses.
  const rank = (item) => (item.label === 'WHERE' ? RANK.keyword - 0.5 : item.label === 'AS' ? RANK.operator : RANK[item.kind]);
  items.sort((a, b) => rank(a) - rank(b));

  // Keywords follow the case being typed, or else the last keyword written.
  const sample = /[A-Za-z]/.test(prefix) ? prefix : ([...before].reverse().find(isKeyword) || { text: '' }).text;
  const lowerCase = sample !== '' && sample === sample.toLowerCase();

  const previous = from > 0 ? sql[from - 1] : '';
  items = items.map((item) => {
    let insert = item.insert;
    if (lowerCase && ['keyword', 'type', 'function', 'value'].includes(item.kind)) insert = insert.toLowerCase();
    if (item.kind === 'keyword' || item.kind === 'operator' || item.label === ',') {
      if (!/\s/.test(sql[to] || '')) insert += ' ';
    }
    if (previous && !/[\s(.]/.test(previous) && !/^[,)]/.test(insert) && item.label !== '(') insert = ' ' + insert;
    return { kind: item.kind, label: item.label, insert, detail: item.detail };
  });
  return { from, to, items, hint: walker.hint };
}

/* ── dropdown ────────────────────────────────────────────── */

const MIRRORED = ['boxSizing', 'width', 'paddingTop', 'paddingRight', 'paddingBottom', 'paddingLeft',
  'borderTopWidth', 'borderRightWidth', 'borderBottomWidth', 'borderLeftWidth', 'fontFamily', 'fontSize',
  'fontWeight', 'fontStyle', 'letterSpacing', 'lineHeight', 'tabSize', 'textIndent', 'textTransform', 'wordSpacing'];

// Where character `index` of a textarea is on screen: a hidden copy of the text, laid
// out the same way, is measured.
function caretPosition(textarea, index) {
  const style = getComputedStyle(textarea);
  const mirror = document.createElement('div');
  for (const property of MIRRORED) mirror.style[property] = style[property];
  Object.assign(mirror.style, { position: 'absolute', visibility: 'hidden', top: '0', left: '0',
    whiteSpace: 'pre-wrap', overflowWrap: 'break-word', overflow: 'hidden' });
  mirror.textContent = textarea.value.slice(0, index);
  const marker = document.createElement('span');
  marker.textContent = '\u200b';
  mirror.append(marker);
  document.body.append(mirror);
  const box = textarea.getBoundingClientRect();
  const position = {
    left: box.left + marker.offsetLeft - textarea.scrollLeft,
    top: box.top + marker.offsetTop - textarea.scrollTop,
    height: marker.offsetHeight,
  };
  mirror.remove();
  return position;
}

// Shows suggestions under the caret of `editor`. getTables() returns the catalog's
// tables. Returns a function that removes the dropdown again.
function attachAutocomplete(editor, getTables) {
  let result = null; // what the open dropdown shows
  let selected = 0;

  const popup = document.createElement('div');
  popup.className = 'complete';
  popup.id = 'complete-list';
  popup.setAttribute('role', 'listbox');
  popup.hidden = true;
  popup.addEventListener('mousedown', (e) => e.preventDefault()); // keep the editor focused
  document.body.append(popup);

  const isOpen = () => !popup.hidden;

  function close() {
    popup.hidden = true;
    result = null;
  }

  function open() {
    if (editor.selectionStart !== editor.selectionEnd) return close();
    result = complete(editor.value, editor.selectionStart, getTables());
    if (!result.items.length && !result.hint) return close();
    selected = 0;
    draw();
  }

  function draw() {
    const rows = result.items.map((item, i) => {
      const row = document.createElement('div');
      row.className = 'complete-item' + (i === selected ? ' active' : '');
      row.setAttribute('role', 'option');
      row.setAttribute('aria-selected', String(i === selected));
      for (const [name, text] of [['label', item.label], ['detail', item.detail], ['kind', item.kind]]) {
        const cell = document.createElement('span');
        cell.className = 'complete-' + name;
        cell.textContent = text;
        row.append(cell);
      }
      row.addEventListener('click', () => accept(i));
      return row;
    });
    const list = document.createElement('div');
    list.className = 'complete-list';
    list.append(...rows);
    const foot = document.createElement('div');
    foot.className = 'complete-hint';
    foot.textContent = [result.hint, result.items.length ? 'Tab to accept · Esc to close' : ''].filter(Boolean).join(' · ');
    popup.replaceChildren(list, foot);
    popup.hidden = false;

    const caret = caretPosition(editor, result.from);
    const below = caret.top + caret.height + 4;
    const fits = below + popup.offsetHeight <= window.innerHeight || caret.top - popup.offsetHeight - 4 < 0;
    popup.style.top = (fits ? below : caret.top - popup.offsetHeight - 4) + 'px';
    popup.style.left = Math.max(8, Math.min(caret.left, window.innerWidth - popup.offsetWidth - 8)) + 'px';
    if (rows[selected]) rows[selected].scrollIntoView({ block: 'nearest' });
  }

  function accept(index) {
    const item = result.items[index];
    editor.focus();
    editor.setSelectionRange(result.from, result.to);
    close();
    // execCommand keeps the browser's undo history, which setRangeText would drop.
    if (!document.execCommand('insertText', false, item.insert)) {
      editor.setRangeText(item.insert, editor.selectionStart, editor.selectionEnd, 'end');
      editor.dispatchEvent(new InputEvent('input', { inputType: 'insertText' }));
    }
  }

  function onInput(e) {
    const type = e.inputType || '';
    const last = editor.value[editor.selectionStart - 1] || '';
    if (type === 'insertText' && /[\w .(,]/.test(last)) open();
    else if (type.startsWith('delete') && isOpen()) open();
    else close();
  }

  function onKeydown(e) {
    if (e.isComposing) return;
    if (e.code === 'Space' && e.ctrlKey) { e.preventDefault(); open(); return; }
    if (!isOpen()) return;
    const count = result.items.length;
    if (e.key === 'Escape') { e.preventDefault(); close(); }
    else if (e.ctrlKey || e.metaKey || e.altKey) close();
    else if (e.key === 'Tab' && !e.shiftKey && count) { e.preventDefault(); accept(selected); }
    else if ((e.key === 'ArrowDown' || e.key === 'ArrowUp') && count && !e.shiftKey) {
      e.preventDefault();
      selected = (selected + (e.key === 'ArrowDown' ? 1 : count - 1)) % count;
      draw();
    } else if (['Enter', 'Tab', 'ArrowLeft', 'ArrowRight', 'ArrowUp', 'ArrowDown', 'Home', 'End', 'PageUp', 'PageDown'].includes(e.key)) close();
  }

  const onScroll = (e) => { if (!popup.contains(e.target)) close(); };
  editor.addEventListener('input', onInput);
  editor.addEventListener('keydown', onKeydown);
  editor.addEventListener('blur', close);
  editor.addEventListener('mousedown', close);
  window.addEventListener('scroll', onScroll, true);
  window.addEventListener('resize', close);

  return () => {
    window.removeEventListener('scroll', onScroll, true);
    window.removeEventListener('resize', close);
    popup.remove();
  };
}

if (typeof window !== 'undefined') window.attachAutocomplete = attachAutocomplete;
if (typeof module !== 'undefined') module.exports = { complete, KEYWORDS };

})();
