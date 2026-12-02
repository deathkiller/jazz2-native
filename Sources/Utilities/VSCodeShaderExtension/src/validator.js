'use strict';

/**
 * When documents are validated: one run per document at a time, a request during it replayed after it, never for a
 * `git:` copy, nothing left of a closed one. The extensions in Sources/Utilities keep identical copies of this file.
 */

/** @p options: accepts(document), run(document, token) dropping its results once token.cancelled, delay(), schemes, log */
function Validator(options) {
	this.options = options;
	this.schemes = options.schemes || ['file', 'untitled'];
	this.timers = new Map();
	this.runs = new Map();
}

Validator.prototype.accepts = function (document) {
	return (document !== undefined && document !== null && this.schemes.indexOf(document.uri.scheme) >= 0 && this.options.accepts(document));
};

/** Validates @p document now, or right after the run in progress; resolves when the run covering this request ended */
Validator.prototype.validate = function (document) {
	if (!this.accepts(document)) {
		return Promise.resolve();
	}
	var key = document.uri.toString();
	var current = this.runs.get(key);
	if (current !== undefined) {
		current.document = document;
		current.again = true;
		return current.promise;
	}
	var self = this;
	var state = { document: document, again: false, token: { cancelled: false }, promise: null };
	this.runs.set(key, state);
	state.promise = Promise.resolve().then(function () {
		return self.options.run(document, state.token);
	}).catch(function (e) {
		if (self.options.log) {
			self.options.log('Validation failed: ' + String(e && e.stack ? e.stack : e));
		}
	}).then(function () {
		self.runs.delete(key);
		if (state.again) {
			return self.validate(state.document);
		}
		return undefined;
	});
	return state.promise;
};

/** Validates @p document once typing pauses */
Validator.prototype.schedule = function (document) {
	if (!this.accepts(document)) {
		return;
	}
	var key = document.uri.toString();
	var self = this;
	clearTimeout(this.timers.get(key));
	this.timers.set(key, setTimeout(function () {
		self.timers.delete(key);
		self.validate(document);
	}, this.options.delay()));
};

/** Drops what's pending for a closed document: its timer, the replay, and the results of the run in progress */
Validator.prototype.forget = function (document) {
	var key = document.uri.toString();
	clearTimeout(this.timers.get(key));
	this.timers.delete(key);
	var current = this.runs.get(key);
	if (current !== undefined) {
		current.again = false;
		current.token.cancelled = true;
	}
};

/** Drops everything pending, of all documents */
Validator.prototype.forgetAll = function () {
	this.timers.forEach(function (timer) {
		clearTimeout(timer);
	});
	this.timers.clear();
	this.runs.forEach(function (current) {
		current.again = false;
		current.token.cancelled = true;
	});
};

module.exports = {
	Validator: Validator
};
