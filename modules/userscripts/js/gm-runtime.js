/*
 * gm-runtime.js - The page side of gsurf's user scripts (GM API)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * One function expression, embedded in the userscripts module as a C
 * string and pasted into every script's wrapper (gsurf-userscripts-wrap.c):
 *
 *   (function () {
 *     var rt = <this file>;
 *     rt(<cfg JSON>, function (GM_info, GM, unsafeWindow, ...) {
 *       <@require sources> <the script>
 *     });
 *   })();
 *
 * cfg (built by the UI process, never by the page):
 *   id, name     the script's id and name (logs)
 *   h            the message handler name, registered ONLY in this
 *                script's isolated world; null for a script in the
 *                page's world (no GM functions then, only GM_info)
 *   d            the delivery function's property name (C -> page)
 *   names        the parameter names of the body, in order
 *   grants       the granted API names (base names: "setValue")
 *   info         GM_info
 *   values       this script's stored values (key -> value)
 *   res          resources: name -> {text, url}
 *   p            URL rules: {all, i: [[re, flags, strip]], e: [...]}
 *   at           "start" | "end" | "idle" | "now"
 *   top          @noframes: the top frame only
 *
 * Everything the page could tamper with is captured before the script
 * runs; in an isolated world the page cannot reach any of it. Messages
 * to the UI process are only requests: the module validates each one.
 */
(function (cfg, body) {
	'use strict';
	var win = window;
	var isTop = false;
	try { isTop = win.top === win; } catch (e) { isTop = false; }

	/* 1. Where it runs: @noframes, then the URL rules (the same
	 *    expressions the UI process compiled from @match/@include/
	 *    @exclude). */
	if (cfg.top && !isTop)
		return;
	var href = String(win.location.href);
	var bare = href.split('#')[0];
	/* An expression PCRE took (where gsurf checked it) but JavaScript
	 * does not ((?i), possessive quantifiers, \A ...) cannot be tested
	 * here: it never includes a page, and it excludes every page -- an
	 * @exclude must not stop working because it failed to compile. */
	function test(rule, failed) {
		try {
			return new RegExp(rule[0], rule[1]).test(rule[2] ? bare : href);
		} catch (e) {
			return failed;
		}
	}
	if (!cfg.p.all && !cfg.p.i.some(function (r) { return test(r, false); }))
		return;
	if (cfg.p.e.some(function (r) { return test(r, true); }))
		return;

	/* 2. The bridge to the UI process (isolated world only). */
	var handler = null;
	if (cfg.h) {
		try { handler = win.webkit.messageHandlers[cfg.h]; } catch (e) { handler = null; }
	}
	var stringify = JSON.stringify, parse = JSON.parse;
	function post(op, data) {
		if (!handler)
			return false;
		data = data || {};
		data.op = op;
		try {
			handler.postMessage(data);
			return true;
		} catch (e) {
			return false;
		}
	}
	function granted(api) {
		return cfg.grants.indexOf(api) >= 0;
	}
	function log() {
		var args = Array.prototype.slice.call(arguments);
		args.unshift('[' + cfg.name + ']');
		console.log.apply(console, args);
	}
	function clone(v) {
		return v === undefined ? undefined : parse(stringify(v));
	}

	/* 3. Values: a synchronous cache of the stored ones; writes go to the
	 *    UI process, which persists them and tells the other tabs. */
	var values = cfg.values || {};
	var listeners = {};
	var nextListener = 1;
	function fire(key, oldValue, newValue, remote) {
		Object.keys(listeners).forEach(function (id) {
			var l = listeners[id];
			if (l.key !== key)
				return;
			try { l.cb(key, clone(oldValue), clone(newValue), remote); } catch (e) { log(e); }
		});
	}
	function getValue(key, def) {
		key = String(key);
		return Object.prototype.hasOwnProperty.call(values, key) ? clone(values[key]) : def;
	}
	function setValue(key, value) {
		key = String(key);
		if (value === undefined)
			return deleteValue(key);
		var json = stringify(value);
		if (json === undefined)
			return deleteValue(key);
		var old = values[key];
		values[key] = parse(json);
		post('set', { key: key, value: json });
		fire(key, old, values[key], false);
	}
	function deleteValue(key) {
		key = String(key);
		if (!Object.prototype.hasOwnProperty.call(values, key))
			return;
		var old = values[key];
		delete values[key];
		post('delete', { key: key });
		fire(key, old, undefined, false);
	}
	function listValues() {
		return Object.keys(values);
	}
	function addValueChangeListener(key, cb) {
		var id = nextListener++;
		listeners[id] = { key: String(key), cb: cb };
		return id;
	}
	function removeValueChangeListener(id) {
		delete listeners[id];
	}

	/* 4. The DOM helpers (no UI process involved). At document-start
	 *    there may be no root element yet: the element is returned at
	 *    once and attached as soon as there is one. */
	function root() {
		return document.head || document.documentElement;
	}
	function attach(el, parent) {
		if (parent || root()) {
			(parent || root()).appendChild(el);
			return;
		}
		var mo = new MutationObserver(function () {
			if (root()) {
				mo.disconnect();
				root().appendChild(el);
			}
		});
		mo.observe(document, { childList: true, subtree: true });
	}
	function addStyle(css) {
		var el = document.createElement('style');
		el.textContent = String(css);
		attach(el, null);
		return el;
	}
	function addElement(parent, tag, attrs) {
		if (typeof parent === 'string') {
			attrs = tag;
			tag = parent;
			parent = null;
		}
		var el = document.createElement(tag);
		Object.keys(attrs || {}).forEach(function (k) {
			if (k === 'textContent')
				el.textContent = attrs[k];
			else
				el.setAttribute(k, attrs[k]);
		});
		attach(el, parent || (/^(script|style|link|meta)$/i.test(tag) ? null : document.body));
		return el;
	}

	/* 5. Requests the UI process carries out. */
	function setClipboard(data) {
		post('clipboard', { text: String(data) });
	}
	function openInTab(url, opts) {
		var active = typeof opts === 'boolean' ? !opts : !!(opts && opts.active);
		var abs;
		try { abs = new URL(String(url), href).href; } catch (e) { abs = String(url); }
		post('open', { url: abs, background: !active });
		return { closed: false, onclose: null, close: function () {} };
	}
	function notification(details, title) {
		if (typeof details !== 'object' || details === null)
			details = { text: String(details), title: title };
		post('notify', { text: String(details.text || ''), title: String(details.title || '') });
		if (typeof details.ondone === 'function')
			setTimeout(function () { details.ondone(false); }, 0);
	}
	var menu = {};
	var nextMenu = 1;
	function registerMenuCommand(caption, fn, opts) {
		var id = opts && typeof opts === 'object' && opts.id !== undefined ? String(opts.id)
			: String(nextMenu++);
		/* Only the top frame's commands can be run (the UI process reaches
		 * the top frame only). */
		if (isTop) {
			menu[id] = fn;
			post('menu', { cid: id, caption: String(caption) });
		}
		return id;
	}
	function unregisterMenuCommand(id) {
		id = String(id);
		if (menu[id]) {
			delete menu[id];
			post('unmenu', { cid: id });
		}
	}
	function getResourceText(name) {
		var r = cfg.res[name];
		return r ? r.text : null;
	}
	function getResourceURL(name) {
		var r = cfg.res[name];
		return r ? r.url : null;
	}

	/* 6. GM_xmlhttpRequest: performed by the UI process (libsoup), only
	 *    to the hosts the script's @connect allows, without cookies. */
	var pending = {};
	var token = Math.random().toString(36).slice(2) + Date.now().toString(36);
	var nextRequest = 1;
	function b64ToBuffer(b64) {
		var bin = atob(b64 || '');
		var out = new Uint8Array(bin.length);
		for (var i = 0; i < bin.length; i++)
			out[i] = bin.charCodeAt(i);
		return out.buffer;
	}
	/* x-user-defined text: one character per byte, those from 0x80 on in
	 * the private use area, as XMLHttpRequest decodes it. It travels as
	 * base64, since a JSON string built in C ends at the first 0 byte. */
	function b64ToByteText(b64) {
		return atob(b64).replace(/[\x80-\xff]/g, function (c) {
			return String.fromCharCode(0xF700 + c.charCodeAt(0));
		});
	}
	/* @data: an ArrayBuffer, or a view, of which only its own part of the
	 * buffer counts (a subarray() shares the whole one). */
	function bufferToB64(data) {
		var bytes = data instanceof ArrayBuffer ? new Uint8Array(data)
			: new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
		var bin = '';
		for (var i = 0; i < bytes.length; i += 0x8000)
			bin += String.fromCharCode.apply(null, bytes.subarray(i, i + 0x8000));
		return btoa(bin);
	}
	function xhrResponse(req, r) {
		var resp = {
			readyState: r.readyState || 4,
			status: r.status || 0,
			statusText: r.statusText || '',
			responseHeaders: r.responseHeaders || '',
			finalUrl: r.finalUrl || req.url,
			context: req.d.context,
			loaded: r.loaded || 0,
			total: r.total || 0,
			lengthComputable: !!r.total,
			error: r.error
		};
		if (r.bytes !== undefined)
			r.text = b64ToByteText(r.bytes);
		if (r.b64 !== undefined) {
			var buf = b64ToBuffer(r.b64);
			var type = req.d.responseType;
			resp.response = type === 'blob' ? new Blob([buf], { type: r.mime || '' }) : buf;
		} else if (r.text !== undefined) {
			resp.responseText = r.text;
			var t = req.d.responseType;
			if (t === 'json') {
				try { resp.response = parse(r.text); } catch (e) { resp.response = null; }
			} else if (t === 'document') {
				try {
					resp.response = new DOMParser().parseFromString(r.text,
						/xml/.test(r.mime || '') ? 'text/xml' : 'text/html');
				} catch (e) { resp.response = null; }
				resp.responseXML = resp.response;
			} else {
				resp.response = r.text;
			}
		}
		return resp;
	}
	function call(d, name, resp) {
		if (typeof d[name] === 'function') {
			try { d[name](resp); } catch (e) { log(e); }
		}
	}
	function xmlhttpRequest(d) {
		d = d || {};
		var rid = token + ':' + (nextRequest++);
		var req = { d: d, url: '', done: false };
		var control = {
			abort: function () {
				if (!req.done && pending[rid])
					post('xhr-abort', { rid: rid });
			}
		};
		function fail(kind, message) {
			setTimeout(function () {
				req.done = true;
				var resp = xhrResponse(req, { readyState: 4, error: message });
				call(d, kind === 'timeout' ? 'ontimeout' : 'onerror', resp);
				call(d, 'onloadend', resp);
				if (req.reject)
					req.reject(resp);
			}, 0);
		}
		req.promise = new Promise(function (resolve, reject) {
			req.resolve = resolve;
			req.reject = reject;
		});
		req.promise.catch(function () {});
		try {
			req.url = new URL(String(d.url), href).href;
		} catch (e) {
			fail('error', 'invalid URL');
			return control;
		}
		if (!isTop) {
			fail('error', 'GM_xmlhttpRequest runs in the top frame only in gsurf');
			return control;
		}
		var data = d.data, binary = false;
		if (data instanceof ArrayBuffer || ArrayBuffer.isView(data)) {
			data = bufferToB64(data);
			binary = true;
		} else if (data !== undefined && data !== null && typeof data !== 'string') {
			if (data instanceof URLSearchParams)
				data = data.toString();
			else {
				fail('error', 'unsupported data type (use a string or an ArrayBuffer)');
				return control;
			}
		}
		var headers = {};
		Object.keys(d.headers || {}).forEach(function (k) {
			headers[String(k)] = String(d.headers[k]);
		});
		pending[rid] = req;
		if (!post('xhr', {
			rid: rid,
			method: String(d.method || 'GET').toUpperCase(),
			url: req.url,
			headers: headers,
			data: data === undefined || data === null ? null : data,
			binary: binary,
			timeout: Number(d.timeout) || 0,
			responseType: String(d.responseType || ''),
			overrideMimeType: d.overrideMimeType ? String(d.overrideMimeType) : null
		})) {
			delete pending[rid];
			fail('error', 'GM_xmlhttpRequest is not available');
		}
		return control;
	}
	/* onreadystatechange for each state from the request's last one up
	 * to @to, as XMLHttpRequest does: 2 (headers), 3 (loading), 4 (done).
	 * The module reports only progress (3) and the end (4), and a small
	 * response may have no progress at all, so the states between are
	 * filled in (#587: it was called once, at load, with 4). */
	function readyTo(req, to, resp) {
		var state;

		for (state = (req.state || 1) + 1; state <= to; state++) {
			req.state = state;
			resp.readyState = state;
			call(req.d, 'onreadystatechange', resp);
		}
		resp.readyState = to;
	}
	function onXhr(m) {
		var req = pending[m.rid];
		if (!req)
			return;
		var resp = xhrResponse(req, m.r || {});
		if (m.ev === 'progress') {
			readyTo(req, 3, resp);
			call(req.d, 'onprogress', resp);
			return;
		}
		delete pending[m.rid];
		req.done = true;
		/* the end: state 4 first (an error, a timeout and an abort end
		 * the request too) */
		readyTo(req, 4, resp);
		if (m.ev === 'load') {
			call(req.d, 'onload', resp);
			req.resolve(resp);
		} else {
			call(req.d, m.ev === 'timeout' ? 'ontimeout' : m.ev === 'abort' ? 'onabort'
				: 'onerror', resp);
			req.reject(resp);
		}
		call(req.d, 'onloadend', resp);
	}

	/* 7. Deliveries from the UI process (top frame only: it can only
	 *    evaluate there): XHR events, menu commands, other tabs' values. */
	if (handler && isTop) {
		try {
			Object.defineProperty(win, cfg.d, {
				configurable: false, enumerable: false, writable: false,
				value: function (m) {
					if (m.t === 'xhr')
						onXhr(m);
					else if (m.t === 'menu' && typeof menu[m.cid] === 'function')
						menu[m.cid]();
					else if (m.t === 'value') {
						var old = values[m.key];
						if (m.deleted)
							delete values[m.key];
						else
							values[m.key] = m.value;
						fire(m.key, old, m.deleted ? undefined : m.value, true);
					}
				}
			});
		} catch (e) { /* a second wrapper in the same world */ }
	}

	/* 8. The API, as the script's grants allow. */
	var api = {
		GM_info: cfg.info,
		unsafeWindow: win
	};
	var GM = { info: cfg.info };
	function provide(base, fn, promised) {
		if (!handler || !granted(base))
			return;
		api['GM_' + base] = fn;
		GM[base] = promised ? function () {
			var args = arguments;
			return new Promise(function (resolve) { resolve(fn.apply(null, args)); });
		} : fn;
	}
	provide('getValue', getValue, true);
	provide('setValue', setValue, true);
	provide('deleteValue', deleteValue, true);
	provide('listValues', listValues, true);
	provide('addValueChangeListener', addValueChangeListener, false);
	provide('removeValueChangeListener', removeValueChangeListener, false);
	provide('addStyle', addStyle, true);
	provide('addElement', addElement, true);
	provide('setClipboard', setClipboard, true);
	provide('openInTab', openInTab, false);
	provide('notification', notification, true);
	provide('registerMenuCommand', registerMenuCommand, false);
	provide('unregisterMenuCommand', unregisterMenuCommand, false);
	provide('getResourceText', getResourceText, true);
	provide('getResourceURL', getResourceURL, true);
	provide('log', log, true);
	if (handler && granted('getResourceURL'))
		GM.getResourceUrl = GM.getResourceURL;
	if (handler && granted('getResourceUrl')) {
		api.GM_getResourceURL = getResourceURL;
		GM.getResourceUrl = function (n) { return Promise.resolve(getResourceURL(n)); };
	}
	if (handler && (granted('xmlhttpRequest') || granted('xmlHttpRequest'))) {
		api.GM_xmlhttpRequest = xmlhttpRequest;
		GM.xmlHttpRequest = function (d) {
			var req = null;
			var p = new Promise(function (resolve, reject) {
				var wrapped = Object.assign({}, d);
				var onload = d && d.onload, onerror = d && d.onerror;
				wrapped.onload = function (r) { if (onload) onload(r); resolve(r); };
				wrapped.onerror = function (r) { if (onerror) onerror(r); reject(r); };
				wrapped.ontimeout = function (r) {
					if (d && d.ontimeout) d.ontimeout(r); reject(r);
				};
				wrapped.onabort = function (r) { if (d && d.onabort) d.onabort(r); reject(r); };
				req = xmlhttpRequest(wrapped);
			});
			p.abort = function () { if (req) req.abort(); };
			return p;
		};
	}
	api.GM = GM;

	/* 9. Run it, when @run-at says. */
	function run() {
		post('ran', { top: isTop });
		body.apply(win, cfg.names.map(function (n) { return api[n]; }));
	}
	if (cfg.at === 'idle')
		setTimeout(run, 0);
	else
		run();
})
