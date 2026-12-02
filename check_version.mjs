/*
Checks the fingerprint of the page in version.js against version.mjs and the files of the checkout

Copyright 2026 Ahmet Inan <inan@aicodix.de>
*/

import fs from "node:fs";
import { execFileSync } from "node:child_process";
import { page_files, fingerprint, running } from "./version.js";

let passed = 0, failed = 0;
function check(name, got, want) {
	if (got === want) {
		++passed;
	} else {
		++failed;
		console.log("FAIL " + name + ": got " + got + ", want " + want);
	}
}

const here = new URL("./", import.meta.url);
const disk = async name => new Uint8Array(fs.readFileSync(new URL(name, here)));

/* the files sw.js lists, without the page's own URL, sw.js last, each once and all of them in the checkout */
const list = page_files(new TextDecoder().decode(await disk("sw.js")));
check("files without ./", list.includes("./"), false);
check("files with the page", list.includes("index.html"), true);
check("files with version.js", list.includes("version.js"), true);
check("files with blake2s.js", list.includes("blake2s.js"), true);
for (const rate of [44100, 48000])
	for (const side of ["encoder", "decoder"])
		check("files with " + side + "_" + rate + ".wasm", list.includes(side + "_" + rate + ".wasm"), true);
check("files end with sw.js", list.at(-1), "sw.js");
check("files each once", new Set(list).size, list.length);
for (const name of list)
	check(name + " exists", fs.existsSync(new URL(name, here)), true);

/* 8 hex digits, the same for the same files, changed by any byte, name or order */
const files = [["a.js", Uint8Array.of(1, 2, 3)], ["b.css", Uint8Array.of(4)]];
const print = fingerprint(files);
check("fingerprint of 8 hex digits", /^[0-9a-f]{8}$/.test(print), true);
check("fingerprint the same again", fingerprint(files.map(([name, bytes]) => [name, bytes.slice()])), print);
check("fingerprint with a byte changed", fingerprint([["a.js", Uint8Array.of(1, 2, 4)], files[1]]) != print, true);
check("fingerprint with a name changed", fingerprint([["c.js", files[0][1]], files[1]]) != print, true);
check("fingerprint with the order changed", fingerprint([files[1], files[0]]) != print, true);
check("fingerprint with a byte moved across files", fingerprint([["a.js", Uint8Array.of(1, 2)], ["b.css", Uint8Array.of(3, 4)]]) != print, true);

/* the page as it runs is the checkout as version.mjs sees it, and a changed file changes it */
const page = await running(disk);
check("running of 8 hex digits", /^[0-9a-f]{8}$/.test(page), true);
check("version.mjs prints the same", execFileSync("node", ["version.mjs"], { cwd: here }).toString().trim(), page);
check("running with a changed file", await running(async name => {
	const bytes = await disk(name);
	return name == "index.html" ? Uint8Array.from([...bytes, 0x20]) : bytes;
}) != page, true);

console.log(passed + " passed, " + failed + " failed");
if (failed)
	process.exit(1);
