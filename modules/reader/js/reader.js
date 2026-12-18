/*
 * reader.js - gsurf reader mode page engine
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Evaluated by the reader module in the main frame, inside the isolated
 * script world "gsurf-reader", right after the vendored Readability.js
 * and Readability-readerable.js (see vendor/PROVENANCE.org): it shares
 * the DOM with the page but none of its JavaScript globals, so the page
 * can neither call these functions nor replace Readability.
 *
 * The module calls, as the last statement of the script it evaluates:
 *
 *   __gsurf_reader.enter(<state>)   reader-toggle on a normal page
 *                                   (after Readability)
 *   __gsurf_reader.apply(<state>)   reader-theme-next, a reconfigure
 *                                   (this file alone)
 *
 * Both return a JSON string the module parses:
 *   { "result": "on", "title": "...", "words": N, "minutes": N }
 *   { "result": "already" }         the page is the reader page already
 *   { "result": "none" }            no article: the page is left alone
 *   { "result": "applied" } | { "result": "inactive" }   apply()
 *   { "result": "error", "message": "..." }
 *
 * State (built by the module, see docs/reader.org):
 *   { mark (the data-gsurf-reader value), theme: { name, background, foreground, muted, accent, link,
 *              code_background, selection, heading, quote,
 *              code_foreground, border },
 *     font_family, heading_font, mono_font,
 *     font_size (px), line_height, max_width (ch),
 *     text_align ("left" | "justify"), css }
 *
 * Leaving reader mode is a reload, done by the module, so nothing here
 * needs to remember the original document.
 */
(function () {
	'use strict';

	/* WebKit gives an ad-hoc script world a fresh global object for each
	 * evaluation, so nothing here may rely on state kept between calls:
	 * whether this document is the reader page is read from the DOM
	 * (the MARK attribute), and each call carries the whole state. */

	/* Marks the reader document (visible to the page world too). Its
	 * value is the module's state.mark, a random token made once per
	 * gsurf process: a page that sets the attribute itself (#581) does
	 * not know it, so it neither passes for the reader page ("already")
	 * nor gets themes applied to it. */
	var MARK = 'data-gsurf-reader';

	/* Whether this document is the reader page made with @state. */
	function is_reader_page(state) {
		var mark = state && typeof state.mark === 'string' ? state.mark : '';

		return mark !== '' &&
			document.documentElement.getAttribute(MARK) === mark;
	}
	/* Average adult silent reading speed, words per minute. */
	var WORDS_PER_MINUTE = 230;
	/* Readability's own success threshold: below this many characters
	 * an extraction only counts when isProbablyReaderable() agrees. */
	var MIN_ARTICLE_CHARS = 500;

	/* State key -> CSS custom property, for the colours. */
	var COLOURS = [
		['background', '--reader-bg'],
		['foreground', '--reader-fg'],
		['muted', '--reader-muted'],
		['accent', '--reader-accent'],
		['link', '--reader-link'],
		['code_background', '--reader-code-bg'],
		['selection', '--reader-selection'],
		['heading', '--reader-heading'],
		['quote', '--reader-quote'],
		['code_foreground', '--reader-code-fg'],
		['border', '--reader-border']
	];

	/*
	 * The static stylesheet. Every colour, font and size comes from a
	 * custom property so a theme or typography change only rewrites the
	 * small #gsurf-reader-theme rule. The :root defaults are the light
	 * theme, used for anything a state leaves out.
	 */
	var BASE_CSS = [
		':root{',
		'--reader-bg:#fdfdfc;--reader-fg:#1f2328;--reader-muted:#656d76;',
		'--reader-accent:#8250df;--reader-link:#0969da;--reader-code-bg:#f3f4f6;',
		'--reader-selection:#cde4ff;--reader-heading:#111418;--reader-quote:#3d444d;',
		'--reader-code-fg:#1f2328;--reader-border:#d8dee4;',
		'--reader-font:serif;--reader-heading-font:sans-serif;--reader-mono-font:monospace;',
		'--reader-font-size:20px;--reader-line-height:1.6;--reader-max-width:70ch;',
		'--reader-text-align:left;}',

		/* Page */
		'html{background:var(--reader-bg);}',
		'body.gsurf-reader{margin:0;background:var(--reader-bg);color:var(--reader-fg);',
		'font-family:var(--reader-font);font-size:var(--reader-font-size);',
		'line-height:var(--reader-line-height);text-rendering:optimizeLegibility;',
		'-webkit-font-smoothing:antialiased;font-kerning:normal;',
		'font-variant-ligatures:common-ligatures;overflow-wrap:break-word;}',
		'::selection{background:var(--reader-selection);}',
		'.gsurf-reader-page{box-sizing:border-box;max-width:var(--reader-max-width);',
		'margin:0 auto;padding:3.5em 1.5em 6em;}',

		/* Header: site, title, byline and reading time */
		'.gsurf-reader-header{margin:0 0 1.6em;}',
		'.gsurf-reader-site{font-family:var(--reader-heading-font);font-size:.72em;',
		'font-weight:600;letter-spacing:.12em;text-transform:uppercase;',
		'color:var(--reader-accent);margin:0 0 1.1em;}',
		'.gsurf-reader-title{font-family:var(--reader-heading-font);font-size:2.15em;',
		'line-height:1.18;font-weight:700;letter-spacing:-.015em;',
		'color:var(--reader-heading);margin:0 0 .55em;text-wrap:balance;}',
		'.gsurf-reader-meta{font-family:var(--reader-heading-font);font-size:.8em;',
		'color:var(--reader-muted);line-height:1.5;}',
		'.gsurf-reader-meta>span+span::before{content:"\\00b7";margin:0 .6em;}',
		'.gsurf-reader-rule{border:0;height:1px;background:var(--reader-border);',
		'margin:0 0 2em;}',

		/* Body text */
		'.gsurf-reader-content{text-align:var(--reader-text-align);hyphens:auto;',
		'-webkit-hyphens:auto;}',
		'.gsurf-reader-content p{margin:0 0 1.15em;}',
		'.gsurf-reader-content a{color:var(--reader-link);text-decoration:underline;',
		'text-decoration-thickness:.06em;text-underline-offset:.18em;}',
		'.gsurf-reader-content a:hover{text-decoration-thickness:.12em;}',
		'.gsurf-reader-content strong,.gsurf-reader-content b{font-weight:700;}',

		/* Headings: a clear, compact scale in the heading font */
		'.gsurf-reader-content h1,.gsurf-reader-content h2,.gsurf-reader-content h3,',
		'.gsurf-reader-content h4,.gsurf-reader-content h5,.gsurf-reader-content h6{',
		'font-family:var(--reader-heading-font);color:var(--reader-heading);',
		'line-height:1.25;font-weight:700;text-align:left;hyphens:manual;',
		'margin:1.9em 0 .6em;letter-spacing:-.01em;}',
		'.gsurf-reader-content h1,.gsurf-reader-content h2{font-size:1.45em;}',
		'.gsurf-reader-content h3{font-size:1.2em;}',
		'.gsurf-reader-content h4{font-size:1.05em;}',
		'.gsurf-reader-content h5,.gsurf-reader-content h6{font-size:.9em;',
		'text-transform:uppercase;letter-spacing:.06em;color:var(--reader-muted);}',

		/* Lists */
		'.gsurf-reader-content ul,.gsurf-reader-content ol{margin:0 0 1.15em;',
		'padding-left:1.5em;}',
		'.gsurf-reader-content li{margin:.3em 0;padding-left:.2em;}',
		'.gsurf-reader-content li::marker{color:var(--reader-accent);}',
		'.gsurf-reader-content dt{font-weight:700;}',
		'.gsurf-reader-content dd{margin:0 0 .8em 1.5em;}',

		/* Quotes */
		'.gsurf-reader-content blockquote{margin:1.6em 0;padding:.1em 0 .1em 1.2em;',
		'border-left:3px solid var(--reader-accent);color:var(--reader-quote);',
		'font-style:italic;}',
		'.gsurf-reader-content blockquote p:last-child{margin-bottom:0;}',

		/* Code */
		'.gsurf-reader-content code,.gsurf-reader-content kbd,',
		'.gsurf-reader-content samp,.gsurf-reader-content pre{',
		'font-family:var(--reader-mono-font);font-variant-ligatures:none;}',
		'.gsurf-reader-content :not(pre)>code,.gsurf-reader-content kbd{',
		'font-size:.84em;background:var(--reader-code-bg);color:var(--reader-code-fg);',
		'padding:.12em .38em;border-radius:4px;}',
		/* Blocks keep the body colour (a whole block in the accent is
		 * hard to read); inline code and kbd use --reader-code-fg. */
		'.gsurf-reader-content pre{font-size:.8em;line-height:1.55;',
		'background:var(--reader-code-bg);color:var(--reader-fg);',
		'padding:1em 1.2em;margin:1.5em 0;border-radius:8px;overflow-x:auto;',
		'text-align:left;hyphens:none;white-space:pre;tab-size:4;',
		'border:1px solid var(--reader-border);}',
		'.gsurf-reader-content pre code{font-size:inherit;background:none;padding:0;',
		'color:inherit;}',

		/* Media and captions */
		'.gsurf-reader-content img,.gsurf-reader-content video,',
		'.gsurf-reader-content svg,.gsurf-reader-content iframe{max-width:100%;',
		'height:auto;}',
		'.gsurf-reader-content img{display:block;margin:1.6em auto;border-radius:6px;}',
		'.gsurf-reader-content figure{margin:2em 0;}',
		'.gsurf-reader-content figure img{margin:0 auto .7em;}',
		'.gsurf-reader-content figcaption,.gsurf-reader-content caption{',
		'font-family:var(--reader-heading-font);font-size:.74em;line-height:1.45;',
		'color:var(--reader-muted);text-align:center;}',

		/* Tables */
		'.gsurf-reader-content table{border-collapse:collapse;margin:1.6em 0;',
		'font-size:.85em;line-height:1.45;display:block;overflow-x:auto;}',
		'.gsurf-reader-content caption{text-align:left;padding:0 0 .6em;}',
		'.gsurf-reader-content th,.gsurf-reader-content td{',
		'border:1px solid var(--reader-border);padding:.45em .75em;text-align:left;}',
		'.gsurf-reader-content th{background:var(--reader-code-bg);',
		'font-family:var(--reader-heading-font);}',

		/* Rules and small print */
		'.gsurf-reader-content hr{border:0;height:1px;background:var(--reader-border);',
		'margin:2.4em 0;}',
		'.gsurf-reader-content small,.gsurf-reader-content sup,',
		'.gsurf-reader-content sub{font-size:.75em;}',
		'.gsurf-reader-content mark{background:var(--reader-selection);',
		'color:inherit;padding:0 .15em;}'
	].join('');

	/* Elements and attributes never carried over from the page. */
	var DROP_ELEMENTS = 'script,style,link,meta,base,object,embed,form,input,button,select,textarea,noscript';

	var engine = {
		observer: null       /* keeps foreign nodes out of the page */
	};

	/* ---------------------------------------------------------------- */
	/* Helpers                                                           */
	/* ---------------------------------------------------------------- */

	function result(obj) {
		return JSON.stringify(obj);
	}

	/* A value is used only if the engine accepts it for @property, so a
	 * bad colour or font list falls back to the base default instead of
	 * breaking the rule. */
	function valid(property, value) {
		if (typeof value !== 'string' || value === '')
			return false;
		if (/[;{}<>\\]/.test(value))
			return false;
		try {
			return CSS.supports(property, value);
		} catch (e) {
			return false;
		}
	}

	/* The custom-property rule for @state. */
	function theme_css(state) {
		var out = [];
		var theme = state.theme || {};
		var i, value;

		for (i = 0; i < COLOURS.length; i++) {
			value = theme[COLOURS[i][0]];
			if (valid('color', value))
				out.push(COLOURS[i][1] + ':' + value);
		}
		if (valid('font-family', state.font_family))
			out.push('--reader-font:' + state.font_family);
		if (valid('font-family', state.heading_font))
			out.push('--reader-heading-font:' + state.heading_font);
		if (valid('font-family', state.mono_font))
			out.push('--reader-mono-font:' + state.mono_font);
		if (typeof state.font_size === 'number' && isFinite(state.font_size))
			out.push('--reader-font-size:' + state.font_size + 'px');
		if (typeof state.line_height === 'number' && isFinite(state.line_height))
			out.push('--reader-line-height:' + state.line_height);
		if (typeof state.max_width === 'number' && isFinite(state.max_width))
			out.push('--reader-max-width:' + state.max_width + 'ch');
		out.push('--reader-text-align:' + (state.text_align === 'justify' ? 'justify' : 'left'));
		return ':root{' + out.join(';') + ';}';
	}

	/* Relative luminance of a computed rgb()/rgba() colour, or -1. */
	function luminance(css) {
		var m = /rgba?\(\s*([\d.]+)[,\s]+([\d.]+)[,\s]+([\d.]+)/.exec(css || '');
		var c, i, lin = [];

		if (!m)
			return -1;
		for (i = 1; i <= 3; i++) {
			c = parseFloat(m[i]) / 255;
			lin.push(c <= 0.03928 ? c / 12.92 : Math.pow((c + 0.055) / 1.055, 2.4));
		}
		return 0.2126 * lin[0] + 0.7152 * lin[1] + 0.0722 * lin[2];
	}

	/* The style element @id in the reader head, created on first use. */
	function style_element(id) {
		var el = document.getElementById(id);

		if (el === null) {
			el = document.createElement('style');
			el.id = id;
			document.head.appendChild(el);
		}
		return el;
	}

	/* Apply @state: the theme rule, the user CSS, and a color-scheme
	 * matching the background so scrollbars and controls follow it. */
	function apply_state(state) {
		var bg;

		style_element('gsurf-reader-theme').textContent = theme_css(state);
		style_element('gsurf-reader-user').textContent =
			typeof state.css === 'string' ? state.css : '';
		bg = getComputedStyle(document.body).backgroundColor;
		document.documentElement.style.colorScheme =
			luminance(bg) >= 0 && luminance(bg) < 0.35 ? 'dark' : 'light';
		document.documentElement.setAttribute('data-gsurf-reader-theme',
			(state.theme && state.theme.name) || '');
	}

	/* Strip what must not run or style the reader page: active elements,
	 * inline event handlers and javascript: URLs (Readability keeps
	 * attributes it does not know about). */
	/* Whether @value, as a URL, runs script. The URL parser drops
	 * leading and trailing C0 controls and spaces and every tab, CR and
	 * LF inside, so "java\tscript:" and "\x01javascript:" run too
	 * (#582); the check sees the value as the parser does. */
	function is_script_url(value) {
		var plain = String(value)
			.replace(/[\t\n\r]/g, '')
			.replace(/^[\u0000-\u0020]+/, '');

		return /^(javascript|vbscript):/i.test(plain);
	}

	function sanitize(root) {
		var nodes, i, j, el, attrs, name;

		nodes = root.querySelectorAll(DROP_ELEMENTS);
		for (i = nodes.length - 1; i >= 0; i--)
			nodes[i].remove();
		nodes = root.querySelectorAll('*');
		for (i = 0; i < nodes.length; i++) {
			el = nodes[i];
			attrs = Array.prototype.slice.call(el.attributes);
			for (j = 0; j < attrs.length; j++) {
				name = attrs[j].name.toLowerCase();
				if (name.indexOf('on') === 0 || name === 'style' ||
				    ((name === 'href' || name === 'src' || name === 'action' ||
				      name === 'formaction' || name === 'xlink:href') &&
				     is_script_url(attrs[j].value)))
					el.removeAttribute(attrs[j].name);
			}
		}
	}

	/* Reading time from the article's words (CJK text counts each
	 * character as a word, which is close to how it is read). */
	function reading_time(text) {
		var words = (text.match(/[぀-ヿ㐀-鿿가-힯]|[^\s぀-ヿ㐀-鿿가-힯]+/g) || []).length;

		return { words: words, minutes: Math.max(1, Math.round(words / WORDS_PER_MINUTE)) };
	}

	/* Keep page scripts that are still running from putting their
	 * overlays back: nodes added straight under <html> or <body> that
	 * are not ours are removed. gsurf's own in-page UI (link hints, the
	 * fallback minibuffer, autofill, keybind help, dark mode's style)
	 * carries data-gsurf-ui and stays. */
	function guard(page) {
		if (typeof MutationObserver === 'undefined')
			return;
		engine.observer = new MutationObserver(function (records) {
			var i, j, node;

			for (i = 0; i < records.length; i++) {
				for (j = 0; j < records[i].addedNodes.length; j++) {
					node = records[i].addedNodes[j];
					if (node !== page && node.nodeType === 1 &&
					    node !== document.head && node !== document.body &&
					    !node.hasAttribute('data-gsurf-ui') &&
					    node.parentNode !== null)
						node.parentNode.removeChild(node);
				}
			}
		});
		engine.observer.observe(document.documentElement, { childList: true });
		engine.observer.observe(document.body, { childList: true });
	}

	/* ---------------------------------------------------------------- */
	/* Building the reader page                                          */
	/* ---------------------------------------------------------------- */

	function text_element(doc, tag, cls, text) {
		var el = doc.createElement(tag);

		el.className = cls;
		el.textContent = text;
		return el;
	}

	/*
	 * build:
	 * @article: Readability's result
	 * @time: reading_time() of it
	 *
	 * Builds the new <html> in an inert document (nothing loads or runs
	 * there) and returns it, to be imported over the live one.
	 */
	function build(article, time, mark) {
		var doc = document.implementation.createHTMLDocument('');
		var html = doc.documentElement;
		var host = location.hostname.replace(/^www\./, '');
		var page, header, meta, site, content, charset, base, style;

		/* <head>: charset, the stylesheet and a <base> so the
		 * article's absolute links stay as Readability resolved them. */
		charset = doc.createElement('meta');
		charset.setAttribute('charset', 'utf-8');
		doc.head.appendChild(charset);
		base = doc.createElement('base');
		base.href = document.baseURI;
		doc.head.appendChild(base);
		doc.title = article.title || document.title;
		style = doc.createElement('style');
		style.id = 'gsurf-reader-base';
		style.textContent = BASE_CSS;
		doc.head.appendChild(style);

		html.setAttribute(MARK, mark);
		if (article.lang)
			html.lang = article.lang;
		if (article.dir)
			html.dir = article.dir;

		/* <body>: one centred column. */
		doc.body.className = 'gsurf-reader';
		page = doc.createElement('main');
		page.className = 'gsurf-reader-page';

		/* The header: site, title, byline, reading time. */
		header = doc.createElement('header');
		header.className = 'gsurf-reader-header';
		site = article.siteName && article.siteName.trim() !== '' ? article.siteName.trim() : host;
		if (site)
			header.appendChild(text_element(doc, 'div', 'gsurf-reader-site', site));
		header.appendChild(text_element(doc, 'h1', 'gsurf-reader-title',
			article.title || document.title || host));
		meta = doc.createElement('div');
		meta.className = 'gsurf-reader-meta';
		if (article.byline && article.byline.trim() !== '')
			meta.appendChild(text_element(doc, 'span', 'gsurf-reader-byline',
				article.byline.trim()));
		meta.appendChild(text_element(doc, 'span', 'gsurf-reader-time',
			time.minutes + ' min read'));
		header.appendChild(meta);
		page.appendChild(header);
		page.appendChild(text_element(doc, 'hr', 'gsurf-reader-rule', ''));

		/* The article itself, parsed in the inert document. */
		content = doc.createElement('article');
		content.className = 'gsurf-reader-content';
		content.innerHTML = article.content;
		sanitize(content);
		page.appendChild(content);

		doc.body.appendChild(page);
		return html;
	}

	/* ---------------------------------------------------------------- */
	/* Entry points                                                      */
	/* ---------------------------------------------------------------- */

	/*
	 * enter:
	 * @state: the module's state
	 *
	 * Parses a clone of the document (the page itself is untouched until
	 * an article is found), then swaps the whole <html> for the reader
	 * page. The URL does not change: there is no navigation.
	 */
	engine.enter = function (state) {
		var clone, article, readerable, time, html, page;

		try {
			if (is_reader_page(state)) {
				apply_state(state);
				return result({ result: 'already' });
			}
			if (typeof Readability !== 'function')
				return result({ result: 'error', message: 'Readability is not loaded' });

			/* 1. Extract from a deep clone; Readability mutates its input. */
			readerable = typeof isProbablyReaderable === 'function'
				? isProbablyReaderable(document) : true;
			clone = document.cloneNode(true);
			article = new Readability(clone).parse();
			if (article === null || typeof article.content !== 'string' ||
			    (article.length < MIN_ARTICLE_CHARS && !readerable) ||
			    (article.textContent || '').trim() === '')
				return result({ result: 'none' });

			/* 2. Swap in the reader page: the old root goes (with its
			 *    stylesheets), constructed stylesheets are dropped. */
			time = reading_time(article.textContent || '');
			html = document.importNode(build(article, time, String(state.mark || '')), true);
			if (document.adoptedStyleSheets !== undefined)
				document.adoptedStyleSheets = [];
			document.replaceChild(html, document.documentElement);
			document.title = article.title || document.title;
			window.scrollTo(0, 0);

			/* 3. Theme, typography, user CSS; then keep it clean. */
			apply_state(state);
			page = document.querySelector('.gsurf-reader-page');
			guard(page);
			return result({
				result: 'on', title: document.title,
				words: time.words, minutes: time.minutes
			});
		} catch (e) {
			return result({ result: 'error', message: String(e && e.message || e) });
		}
	};

	/*
	 * apply:
	 * @state: the module's state
	 *
	 * A new theme or typography for a page already in reader mode;
	 * nothing on any other page.
	 */
	engine.apply = function (state) {
		try {
			if (!is_reader_page(state))
				return result({ result: 'inactive' });
			apply_state(state);
			return result({ result: 'applied' });
		} catch (e) {
			return result({ result: 'error', message: String(e && e.message || e) });
		}
	};

	globalThis.__gsurf_reader = engine;
})();
