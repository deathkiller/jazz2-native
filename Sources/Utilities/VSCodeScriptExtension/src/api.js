'use strict';

/**
 * The API the game registers for scripts, as the game writes it with `/script-api` (see tools/generate-api.js), indexed
 * for lookups by name. One index per context, the JJ2+ API (`legacy`) and the native one (`resurrection`) have nothing
 * in common but the built-in types.
 *
 * No `vscode` import - the tests load this module in plain JS.
 */

function qualified(entry) {
	return (entry.namespace ? entry.namespace + '::' + entry.name : entry.name);
}

/**
 * `get_x`/`set_x` as the property `x`: the game registers them without the `property` keyword (accessor mode 2), so
 * the name and the parameters tell; returns {name, getter} or null
 */
function accessorOf(func, isMethod) {
	var match = /^(get|set)_(\w+)$/.exec(func.name);
	if (!match) {
		return null;
	}
	var count = (func.params || []).length;
	var isGetter = (match[1] === 'get');
	var ok = func.property || (isGetter ? count <= 1 && func.returnType !== 'void' : count >= 1 && count <= 2);
	return (ok ? { name: match[2], getter: isGetter } : null);
}

function pushTo(map, key, value) {
	if (!Object.prototype.hasOwnProperty.call(map, key)) {
		map[key] = [];
	}
	map[key].push(value);
}

/**
 * The parts of a type as it's written: `const array<jjOBJ@>@ &in` gives base `array`, args `['jjOBJ@']`, handle.
 * @returns {{base: string, args: Array<string>, handle: boolean, arrayOf: (string|null), text: string}}
 */
function parseType(text) {
	var t = String(text || '').trim();
	t = t.replace(/\s*&\s*(in|out|inout)?\s*$/, '').replace(/^const\s+/, '').replace(/\s+const$/, '').trim();
	var handle = false;
	while (/@\s*$/.test(t)) {
		handle = true;
		t = t.replace(/@\s*$/, '').trim();
	}
	t = t.replace(/^const\s+/, '').trim();
	if (/\[\]$/.test(t)) {
		return { base: 'array', args: [t.substring(0, t.length - 2)], handle: handle, arrayOf: t.substring(0, t.length - 2), text: t };
	}
	var lt = t.indexOf('<');
	if (lt < 0 || t.charAt(t.length - 1) !== '>') {
		return { base: t, args: [], handle: handle, arrayOf: null, text: t };
	}
	var inner = t.substring(lt + 1, t.length - 1);
	var args = [];
	var depth = 0;
	var from = 0;
	for (var i = 0; i < inner.length; i++) {
		var c = inner.charAt(i);
		if (c === '<') {
			depth++;
		} else if (c === '>') {
			depth--;
		} else if (c === ',' && depth === 0) {
			args.push(inner.substring(from, i).trim());
			from = i + 1;
		}
	}
	args.push(inner.substring(from).trim());
	var base = t.substring(0, lt).trim();
	return { base: base, args: args, handle: handle, arrayOf: (base === 'array' ? args[0] : null), text: t };
}

/** The type without `const`, references and handles, for display and lookups, e.g. `jjOBJ` of `const jjOBJ@ &in` */
function plainType(text) {
	var parsed = parseType(text);
	return parsed.text;
}

/** Replaces the subtypes of a template (`T`) in a type of its member by the arguments of an instance */
function substitute(type, subTypes, args) {
	if (!subTypes || subTypes.length === 0 || !args || args.length === 0) {
		return type;
	}
	var out = type;
	for (var i = 0; i < subTypes.length && i < args.length; i++) {
		out = out.replace(new RegExp('\\b' + subTypes[i] + '\\b', 'g'), args[i]);
	}
	return out;
}

function ApiIndex(data, contextName) {
	this.context = contextName;
	this.types = {};
	this.functions = {};
	this.variables = {};
	this.namespaces = {};
	this.hooks = (data && data.hooks) ? data.hooks : [];
	this.all = { types: [], functions: [], variables: [] };
	if (!data) {
		return;
	}

	var self = this;
	var namespaceOf = function (name) {
		if (!Object.prototype.hasOwnProperty.call(self.namespaces, name)) {
			self.namespaces[name] = { name: name, types: [], functions: [], variables: [], values: [] };
		}
		return self.namespaces[name];
	};

	(data.types || []).forEach(function (type) {
		var entry = self.prepareType(type);
		self.all.types.push(entry);
		self.types[qualified(type)] = entry;
		if (!Object.prototype.hasOwnProperty.call(self.types, type.name)) {
			self.types[type.name] = entry;
		}
		if (type.namespace) {
			var ns = namespaceOf(type.namespace);
			ns.types.push(entry);
			if (type.kind === 'enum') {
				(type.values || []).forEach(function (value) {
					ns.values.push({ name: value.name, value: value.value, enumType: entry });
				});
			}
		}
	});

	(data.functions || []).forEach(function (func) {
		// Global accessors are variables of the name
		var accessor = accessorOf(func, false);
		if (accessor) {
			var name = accessor.name;
			var key = (func.namespace ? func.namespace + '::' + name : name);
			var variable = self.variables[key];
			if (!variable) {
				variable = { name: name, namespace: func.namespace, type: null, readOnly: true, accessor: true, doc: null };
				self.variables[key] = variable;
				self.all.variables.push(variable);
				if (func.namespace) {
					namespaceOf(func.namespace).variables.push(variable);
				}
			}
			if (accessor.getter) {
				variable.type = func.returnType;
				variable.indexed = (func.params || []).length === 1;
				variable.doc = variable.doc || func.doc || null;
				variable.declaration = func.declaration;
			} else {
				variable.readOnly = false;
				if (!variable.type && func.params && func.params.length !== 0) {
					variable.type = func.params[func.params.length - 1].type;
				}
				variable.doc = variable.doc || func.doc || null;
			}
			return;
		}
		self.all.functions.push(func);
		pushTo(self.functions, qualified(func), func);
		if (func.namespace) {
			pushTo(self.functions, func.name, func);
			namespaceOf(func.namespace).functions.push(func);
		}
	});

	(data.variables || []).forEach(function (variable) {
		var entry = {
			name: variable.name, namespace: variable.namespace, type: variable.type, readOnly: !!variable.const,
			doc: variable.doc || null, declaration: (variable.const ? 'const ' : '') + variable.type + ' ' + variable.name
		};
		self.all.variables.push(entry);
		self.variables[qualified(variable)] = entry;
		if (variable.namespace) {
			namespaceOf(variable.namespace).variables.push(entry);
		}
	});
}

/** Splits the methods of a type into properties (accessors and fields) and methods by name */
ApiIndex.prototype.prepareType = function (type) {
	var entry = {
		name: type.name, namespace: type.namespace, kind: type.kind, script: !!type.script, doc: type.doc || null,
		subTypes: type.subTypes || [], base: type.base || null, interfaces: type.interfaces || [],
		values: type.values || [], signature: type.signature || null, aliasOf: type.aliasOf || null,
		constructors: type.constructors || [], funcdefs: type.funcdefs || [],
		properties: {}, methods: {}, operators: {}
	};
	(type.properties || []).forEach(function (property) {
		entry.properties[property.name] = {
			name: property.name, type: property.type, readOnly: !!property.readOnly, access: property.access || null,
			doc: property.doc || null, declaration: property.type + ' ' + property.name
		};
	});
	(type.methods || []).forEach(function (method) {
		var accessor = accessorOf(method, true);
		if (accessor) {
			var name = accessor.name;
			var property = entry.properties[name];
			if (!property) {
				property = { name: name, type: null, readOnly: true, accessor: true, doc: null };
				entry.properties[name] = property;
			}
			if (accessor.getter) {
				property.type = method.returnType;
				property.indexed = (method.params || []).length === 1;
				property.doc = property.doc || method.doc || null;
				property.declaration = method.returnType + ' ' + name;
			} else {
				property.readOnly = false;
				if (!property.type && method.params && method.params.length !== 0) {
					property.type = method.params[method.params.length - 1].type;
					property.declaration = property.type + ' ' + name;
				}
				property.doc = property.doc || method.doc || null;
			}
			return;
		}
		if (/^op[A-Z]/.test(method.name)) {
			pushTo(entry.operators, method.name, method);
		} else {
			pushTo(entry.methods, method.name, method);
		}
	});
	return entry;
};

/** The type of a name, also of an instance of a template (`array<int>`), or null */
ApiIndex.prototype.findType = function (typeText) {
	var parsed = parseType(typeText);
	var type = this.types[parsed.base];
	if (!type) {
		var scoped = /([^:]+)$/.exec(parsed.base);
		type = (scoped ? this.types[scoped[1]] : null);
	}
	if (!type && this.types[typeText]) {
		type = this.types[typeText];
	}
	return type || null;
};

/** What indexing a value of the type gives, `array<T>` and `T[]` give `T`, others by their `opIndex`, or null */
ApiIndex.prototype.elementType = function (typeText) {
	var parsed = parseType(typeText);
	if (parsed.arrayOf !== null) {
		return parsed.arrayOf;
	}
	var type = this.findType(typeText);
	if (type && type.operators.opIndex && type.operators.opIndex.length !== 0) {
		return substitute(type.operators.opIndex[0].returnType, type.subTypes, parsed.args);
	}
	return null;
};

/** A property of the type and of its base types, or null; the type is the one of the instance (`T` substituted) */
ApiIndex.prototype.findProperty = function (typeText, name) {
	var parsed = parseType(typeText);
	var type = this.findType(typeText);
	var guard = 0;
	while (type && guard++ < 16) {
		var property = type.properties[name];
		if (property) {
			var copy = Object.assign({}, property);
			copy.type = substitute(property.type, type.subTypes, parsed.args);
			copy.owner = type;
			return copy;
		}
		type = (type.base ? this.findType(type.base) : null);
	}
	return null;
};

/** The overloads of a method of the type and of its base types, or [] */
ApiIndex.prototype.findMethods = function (typeText, name) {
	var parsed = parseType(typeText);
	var type = this.findType(typeText);
	var guard = 0;
	while (type && guard++ < 16) {
		var methods = type.methods[name];
		if (methods && methods.length !== 0) {
			return methods.map(function (method) {
				var copy = Object.assign({}, method);
				copy.returnType = substitute(method.returnType, type.subTypes, parsed.args);
				copy.params = (method.params || []).map(function (p) {
					return Object.assign({}, p, { type: substitute(p.type, type.subTypes, parsed.args) });
				});
				copy.owner = type;
				return copy;
			});
		}
		type = (type.base ? this.findType(type.base) : null);
	}
	return [];
};

/** All members of the type and of its base types, the nearest ones win: {properties: [], methods: []} */
ApiIndex.prototype.membersOf = function (typeText) {
	var properties = [];
	var methods = [];
	var seen = {};
	var type = this.findType(typeText);
	var guard = 0;
	while (type && guard++ < 16) {
		var name;
		for (name in type.properties) {
			if (Object.prototype.hasOwnProperty.call(type.properties, name) && !seen[name]) {
				seen[name] = true;
				properties.push(this.findProperty(typeText, name));
			}
		}
		for (name in type.methods) {
			if (Object.prototype.hasOwnProperty.call(type.methods, name) && !seen[name]) {
				seen[name] = true;
				methods.push({ name: name, overloads: this.findMethods(typeText, name) });
			}
		}
		type = (type.base ? this.findType(type.base) : null);
	}
	return { properties: properties, methods: methods };
};

/** The overloads of a global function by its name, qualified or not, or [] */
ApiIndex.prototype.findFunctions = function (name) {
	return this.functions[name] || [];
};

/** A global variable by its name, qualified or not, or null */
ApiIndex.prototype.findVariable = function (name) {
	return this.variables[name] || null;
};

/** A namespace, also an enum used as one (`STRING::Size::SMALL`), with what it contains, or null */
ApiIndex.prototype.findNamespace = function (name) {
	if (Object.prototype.hasOwnProperty.call(this.namespaces, name)) {
		return this.namespaces[name];
	}
	var type = this.types[name];
	if (type && type.kind === 'enum') {
		return {
			name: name, types: [], functions: [], variables: [],
			values: type.values.map(function (value) { return { name: value.name, value: value.value, enumType: type }; })
		};
	}
	return null;
};

/** The value of an enum by its name, `NS::VALUE` or just `VALUE`, or null */
ApiIndex.prototype.findEnumValue = function (name) {
	var parts = name.split('::');
	var valueName = parts.pop();
	if (parts.length !== 0) {
		var ns = this.findNamespace(parts.join('::'));
		if (!ns) {
			return null;
		}
		for (var i = 0; i < ns.values.length; i++) {
			if (ns.values[i].name === valueName) {
				return ns.values[i];
			}
		}
		return null;
	}
	for (var t = 0; t < this.all.types.length; t++) {
		var type = this.all.types[t];
		if (type.kind !== 'enum' || type.namespace) {
			continue;
		}
		for (var v = 0; v < type.values.length; v++) {
			if (type.values[v].name === valueName) {
				return { name: valueName, value: type.values[v].value, enumType: type };
			}
		}
	}
	return null;
};

/**
 * Copies the docs and the hooks of @p bundled into @p fresh, the API the game wrote has neither - entries are matched
 * by their names and declarations, what the bundled API doesn't have stays without docs. Returns @p fresh.
 */
function mergeDocs(fresh, bundled) {
	var freshContexts = (fresh && fresh.contexts) || {};
	var bundledContexts = (bundled && bundled.contexts) || {};
	Object.keys(freshContexts).forEach(function (name) {
		var source = bundledContexts[name];
		var target = freshContexts[name];
		if (!source) {
			return;
		}
		var docs = {};
		var keyOf = function (owner, entry) {
			return owner + '|' + (entry.declaration || entry.name);
		};
		(source.types || []).forEach(function (type) {
			var owner = qualified(type);
			docs['type|' + owner] = type.doc;
			['properties', 'methods', 'constructors', 'values'].forEach(function (list) {
				(type[list] || []).forEach(function (entry) {
					docs[list + '|' + keyOf(owner, entry)] = entry.doc;
				});
			});
		});
		(source.functions || []).forEach(function (f) { docs['function|' + keyOf(f.namespace || '', f)] = f.doc; });
		(source.variables || []).forEach(function (v) { docs['variable|' + keyOf(v.namespace || '', v)] = v.doc; });

		(target.types || []).forEach(function (type) {
			var owner = qualified(type);
			type.doc = type.doc || docs['type|' + owner] || undefined;
			['properties', 'methods', 'constructors', 'values'].forEach(function (list) {
				(type[list] || []).forEach(function (entry) {
					entry.doc = entry.doc || docs[list + '|' + keyOf(owner, entry)] || undefined;
				});
			});
		});
		(target.functions || []).forEach(function (f) { f.doc = f.doc || docs['function|' + keyOf(f.namespace || '', f)] || undefined; });
		(target.variables || []).forEach(function (v) { v.doc = v.doc || docs['variable|' + keyOf(v.namespace || '', v)] || undefined; });
		target.hooks = target.hooks || source.hooks;
	});
	return fresh;
}

/** One index per context of the API data, see the header of this file */
function createIndexes(data) {
	var contexts = (data && data.contexts) ? data.contexts : {};
	var indexes = {};
	for (var name in contexts) {
		if (Object.prototype.hasOwnProperty.call(contexts, name)) {
			indexes[name] = new ApiIndex(contexts[name], name);
		}
	}
	return indexes;
}

module.exports = {
	ApiIndex: ApiIndex,
	createIndexes: createIndexes,
	mergeDocs: mergeDocs,
	parseType: parseType,
	plainType: plainType,
	substitute: substitute,
	qualified: qualified
};
