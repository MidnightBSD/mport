# SPDX-License-Identifier: BSD-2-Clause
#
# Select the non-debug base packages from flat NO_ROOT install metadata.
# Emit an mtree manifest for restoring attributes and one path-sorted plist
# input per package. The profile lists packages in dependency order.

function fail(message)
{
	print message > "/dev/stderr"
	failed = 1
	exit 1
}

FILENAME == profile {
	sub(/#.*/, "")
	if (NF != 0)
		packages[$1] = 1
	next
}

/^[[:space:]]*(#|$)/ { next }

{
	path = $1
	if (path != "." && path !~ /^\.\//)
		fail("Expected flat stage metadata: " path)
	type = owner = group = mode = taglist = ""
	for (i = 2; i <= NF; i++) {
		if ($i ~ /^type=/) type = substr($i, 6)
		if ($i ~ /^uname=/) owner = substr($i, 7)
		if ($i ~ /^gname=/) group = substr($i, 7)
		if ($i ~ /^mode=/) mode = substr($i, 6)
		if ($i ~ /^tags=/) taglist = substr($i, 6)
	}
	if (type == "dir") {
		dirs[path] = $0
		attrs[path] = owner "," group "," mode
	}

	if (path == "." || path ~ /^\.\/(dev|proc|var\/db\/mport)(\/|$)/ ||
	    path ~ /^\.\/var\/db\/(etcupdate|mergemaster)(\/|$)/ ||
	    path ~ /^\.\/etc\/(passwd|pwd\.db|spwd\.db)$/ ||
	    path ~ /^\.\/etc\/ssh\/ssh_host_/ ||
	    path == "./var/db/services.db" || path == "./boot/kernel/linker.hints")
		next

	pkg = config = variant = ""
	count = split(taglist, tags, ",")
	for (i = 1; i <= count; i++) {
		if (tags[i] ~ /^package=/) pkg = substr(tags[i], 9)
		else if (tags[i] == "config") config = tags[i]
		else if (tags[i] != "" && tags[i] != "release") variant = tags[i]
	}
	if (kernel) {
		if (path !~ /^\.\/boot\/kernel\//)
			next
		pkg = "kernel"
	} else if (pkg != "" && path ~ /^\.\/boot\//) {
		pkg = "bootloader"
	}
	if (!(pkg in packages) || variant != "")
		next
	if (path ~ /[\\[:cntrl:]]/ || path ~ /(^|\/)\.\.(\/|$)/)
		fail("Unsupported path in selected package " pkg ": " path)
	if (type != "file" && type != "link" && type != "dir")
		fail("Unsupported file type in selected package " pkg ": " path)
	if (path in selected && selected[path] != pkg)
		fail("Conflicting package tags for " path)

	selected[path] = pkg
	rows[path] = $0
	prefix = ""
	if (type == "dir")
		prefix = "@dir(" attrs[path] ") "
	else if (config != "" && type == "file")
		prefix = "@config "
	plist[path] = prefix substr(path, 2)
}

END {
	if (failed)
		exit 1
	print "#mtree 2.0" > manifest
	print ". type=dir uname=root gname=wheel mode=0755" > manifest
	for (path in selected) {
		pkg = selected[path]
		print path "\t" plist[path] > (outdir "/" pkg ".paths")
		if (!(path in dirs))
			print rows[path] > manifest
		parent = path
		if (path in dirs)
			needed_dirs[pkg, path] = 1
		while (sub(/\/[^\/]+$/, "", parent) && parent != ".")
			needed_dirs[pkg, parent] = 1
	}
	for (key in needed_dirs) {
		split(key, parts, SUBSEP)
		pkg = parts[1]
		path = parts[2]
		if (!(path in dirs)) {
			if (!kernel)
				fail("Missing directory metadata for " path)
			dirs[path] = path " type=dir uname=root gname=wheel mode=0755"
			attrs[path] = "root,wheel,0755"
		}
		if (!(path in selected) || selected[path] != pkg)
			print path "\t@dir(" attrs[path] ") " substr(path, 2) > (outdir "/" pkg ".paths")
		if (!(path in written)) {
			print dirs[path] > manifest
			written[path] = 1
		}
	}
}
