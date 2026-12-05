let projects = {
	'test.cmplGfx' : {
		base: '/Cmpl/cmplGfx/test/',
		main: 'testGfx.cmpl',
		flags: ['libGfx', 'libFile'],
		files: [
			'./asset/font/NokiaPureText.ttf',
			'./asset/font/NokiaPureTextBold.ttf',
			'./asset/font/NokiaPureTextLight.ttf',
			'./asset/font/Release_notes_NokiaPure Text.txt',
			'./asset/image/david.png',
			'./asset/image/download.jpg',
			'./asset/image/forest.jpg',
			'./asset/image/garden.png',
			'./asset/image/heightmap.png',
			'./asset/image/texture.png',
			'./asset/image/texture_nature_01.png',
			'./asset/lut3d/exo-identity.png',
			'./asset/lut3d/identity.png',
			'./asset/lut3d/obs-guide-lut.png',
			'./asset/mesh/teapot.obj',
			'./demo/Biorhythm.cmpl',
			'./demo/Clock.cmpl',
			'./demo/ImageViewer.cmpl',
			'./demo/Magnifyer.cmpl',
			'./demo/Planets.cmpl',
			'./demo/Primes.cmpl',
			'./demo/StarField.cmpl',
			'./demo/Sunflower.cmpl',
			'./draw.2d/L-System.cmpl',
			'./draw.2d/Pattern8x8.cmpl',
			'./draw.2d/PlotFixed32.cmpl',
			'./draw.2d/PlotMath.cmpl',
			'./draw.2d/draw.bezier.cmpl',
			'./draw.2d/draw.image.cmpl',
			'./draw.2d/draw.rounded.rect.cmpl',
			'./draw.2d/draw.test.cmpl',
			'./draw.3d/RayTracer.cmpl',
			'./draw.3d/RayTracer.interactive.cmpl',
			'./draw.3d/draw.mesh.cmpl',
			'./draw.3d/height.map.cmpl',
			'./draw.3d/parametric.cmpl',
			'./games/2048.cmpl',
			'./games/FloodIt.cmpl',
			'./image.fx/BarrelDistort.cmpl',
			'./image.fx/Blending.cmpl',
			'./image.fx/ColorMatrix.cmpl',
			'./image.fx/Dithering.cmpl',
			'./image.fx/Histogram.cmpl',
			'./image.fx/MaskedBlur.cmpl',
			'./image.fx/PerspectiveDistort.cmpl',
			'./image.fx/Transform.cmpl',
			'./image.fx/lookup-ease.cmpl',
			'./image.fx/lookup-levels.cmpl',
			'./image.fx/lookup-linear.cmpl',
			'./image.fx/lookup-lut3d.cmpl',
			'./image.fx/lookup-manual.cmpl',
			'./image.fx/select-hsl.cmpl',
			'./image.pd/2d.ImageDiff.cmpl',
			'./image.pd/Blobs.cmpl',
			'./image.pd/ComplexDomainColoring.cmpl',
			'./image.pd/Mandelbrot.cmpl',
			'./image.pd/PlaneDeform.cmpl',
			'./image.pd/YinYang.cmpl',
			'./testGfx.cmpl',
			'./widget/Calculator.cmpl',
			'./widget/DatePicker.cmpl',
			'./widget/LayoutAlign.cmpl',
			'./widget/LayoutTest.cmpl',
			'./widget/TreeView.cmpl',
			'./widget/WidgetTest.cmpl',
		]
	},
	'test.cmplStd' : {
		base: '/Cmpl/cmplStd/test/',
		main: 'test.cmpl',
		flags: ['libFile'],
		files: [
			'./Cmpl.cmpl',
			'./doc/cmpl.intro.cmpl',
			'./doc/decl.array.cmpl',
			'./doc/decl.array.literal.cmpl',
			'./doc/decl.array.multidim.cmpl',
			'./doc/decl.array.slicing.cmpl',
			'./doc/decl.dictionary.cmpl',
			'./doc/decl.enum.cmpl',
			'./doc/decl.function.cmpl',
			'./doc/decl.function.constructor.cmpl',
			'./doc/decl.function.pure.cmpl',
			'./doc/decl.function.reflection.cmpl',
			'./doc/decl.inline.cmpl',
			'./doc/decl.inline.constructor.cmpl',
			'./doc/decl.inline.expression.cmpl',
			'./doc/decl.inline.operator.cmpl',
			'./doc/decl.record.cmpl',
			'./doc/decl.record.extend.cmpl',
			'./doc/decl.record.literal.cmpl',
			'./doc/decl.record.member.cmpl',
			'./doc/decl.record.method.cmpl',
			'./doc/decl.record.packed.cmpl',
			'./doc/decl.record.static.cmpl',
			'./doc/decl.variable.cmpl',
			'./doc/errors.rt/decl.dictionary.cmpl',
			'./doc/errors.rt/decl.enum.cmpl',
			'./doc/errors/decl.dictionary.cmpl',
			'./doc/errors/decl.enum.cmpl',
			'./doc/errors/decl.function.nested.cmpl',
			'./doc/errors/decl.function.pure.cmpl',
			'./doc/errors/decl.record.method.cmpl',
			'./doc/expr.assignment.cmpl',
			'./doc/expr.binary.cmpl',
			'./doc/expr.inline.emit.cmpl',
			'./doc/expr.logical.cmpl',
			'./doc/expr.precedence.cmpl',
			'./doc/expr.primary.cmpl',
			'./doc/expr.static.cmpl',
			'./doc/expr.unary.cmpl',
			'./doc/lex.comment.cmpl',
			'./doc/lex.identifier.cmpl',
			'./doc/lex.literal.number.cmpl',
			'./doc/lex.literal.string.cmpl',
			'./doc/lex.operator.cmpl',
			'./doc/stmt.block.cmpl',
			'./doc/stmt.break.cmpl',
			'./doc/stmt.continue.cmpl',
			'./doc/stmt.declaration.cmpl',
			'./doc/stmt.expression.cmpl',
			'./doc/stmt.expression.static.cmpl',
			'./doc/stmt.for.cmpl',
			'./doc/stmt.if.cmpl',
			'./doc/stmt.if.decl.cmpl',
			'./doc/stmt.if.static.cmpl',
			'./doc/stmt.if.static.platform.cmpl',
			'./doc/stmt.inline.file.cmpl',
			'./doc/stmt.return.cmpl',
			'./doc/test.inline.file.included.cmpl',
			'./doc/type.builtin.const.cmpl',
			'./doc/type.builtin.raise.cmpl',
			'./doc/type.builtin.recover.cmpl',
			'./doc/type.builtin.types.cmpl',
			'./doc/vm.instruction.f32.cmpl',
			'./doc/vm.instruction.f64.cmpl',
			'./doc/vm.instruction.i32.cmpl',
			'./doc/vm.instruction.i64.cmpl',
			'./doc/vm.instruction.mem.cmpl',
			'./doc/vm.instruction.p128.cmpl',
			'./doc/vm.instruction.stk.cmpl',
			'./doc/vm.instruction.sys.cmpl',
			'./doc/vm.instruction.u32.cmpl',
			'./doc/vm.instruction.u64.cmpl',
			'./doc/vm.overview.cmpl',
			'./extra/BitwiseArithmetic.cmpl',
			'./extra/bench/DNA.K-mers/k-mers.cmpl',
			'./extra/bench/DNA.K-mers/k-mers.cpp',
			'./extra/bench/DNA.K-mers/k-mers.py',
			'./extra/bench/DNA.K-mers/results.txt',
			'./extra/bench/simd.complex.mul.cmpl',
			'./regr/decl.initialization.fun.cmpl',
			'./regr/decl.refdefinition.var.cmpl',
			'./regr/if.then.else-opt.all-any.cmpl',
			'./regr/if.then.else-opt.branching.cmpl',
			'./regr/struct.as.function.cmpl',
			'./regr/struct.packings.cmpl',
			'./regr/test.debug.errors.cmpl',
			'./regr/test.inline.function.cmpl',
			'./regr/test.operator.cmpl',
			'./regr/test.overload.vararg.cmpl',
			'./regr/test.polyEval.cmpl',
			'./regr/test.raise.array.args.cmpl',
			'./regr/test.return.cmpl',
			'./regr/test.stacktrace.cmpl',
			'./test.cmpl',
			'./unit/lang/assign.check.cmpl',
			'./unit/lang/emit.cmpl',
			'./unit/lang/function.cmpl',
			'./unit/lang/init.array.cmpl',
			'./unit/lang/init.member.cmpl',
			'./unit/lang/init.method.cmpl',
			'./unit/lang/init.reference.cmpl',
			'./unit/lang/init.variable.cmpl',
			'./unit/lang/inlineMacros.cmpl',
			'./unit/lang/lex.literals.cmpl',
			'./unit/lang/lookup.cmpl',
			'./unit/lang/memory.cmpl',
			'./unit/lang/op.cmp.float.cmpl',
			'./unit/lang/overload.inline.cmpl',
			'./unit/lang/pointer.cmpl',
			'./unit/lang/pure.function.cmpl',
			'./unit/lang/recPacking.cmpl',
			'./unit/lang/recUnion.cmpl',
			'./unit/lang/recover.cmpl',
			'./unit/lang/reflect.basic.cmpl',
			'./unit/lang/reflect.globals.cmpl',
			'./unit/lang/reflect.serialize.cmpl',
			'./unit/lang/static.expression.cmpl',
			'./unit/lang/static.statement.cmpl',
			'./unit/lang/sys.Platform.cmpl',
			'./unit/lang/testCast.cmpl',
			'./unit/lang/useOperator.cmpl',
			'./unit/math/test.Complex.cmpl',
			'./unit/math/test.Math.cmpl',
			'./unit/math/test.Numbers.cmpl',
			'./unit/math/test.Polynomial.cmpl',
			'./unit/math/test.UintBig.cmpl',
			'./unit/math/test.ext.Fixed32.cmpl',
			'./unit/math/test.ext.Float64.cmpl',
			'./unit/math/test.ext.Float64.frexp.cmpl',
			'./unit/math/test.ext.Integer.cmpl',
			'./unit/math/test.ext.Integer.impl',
			'./unit/text/test.fmt.Datetime.cmpl',
			'./unit/text/test.fmt.Fixed32.cmpl',
			'./unit/text/test.fmt.Float64.cmpl',
			'./unit/text/test.fmt.Number.cmpl',
			'./unit/time/test.Datetime.cmpl',
			'./unit/time/test.Timestamp.cmpl',
			'./unit/time/test.Timeunit.cmpl',
			'./unit/time/test.Timezone.cmpl',
		]
	},
	'test.cmplFile' : {
		base: '/Cmpl/cmplFile/test/',
		main: 'hello.world.cmpl',
		flags: ['libFile'],
		files: [
			{path: '~/out/', content: ''}, // create the output directory for temporary files
			{path: '/cmplGfx/test/asset/image/david.png', url: '/Cmpl/cmplGfx/test/asset/image/david.png'},

			'./file.write.cmpl',
			'./hello.world.cmpl',
			'./test.base64.cmpl',
			'./xpr/Evaluator.cmpl',
			'./xpr/Lexer.cmpl',
			'./xpr/Parser.cmpl',
			'./xpr/TestExpr.cmpl',
			'./xpr/TestImage.cmpl',
		]
	},
	'test.cmplDoc' : {
		base: '/Cmpl/cmplStd/test/',
		exec: '-profile -ast -doc/a -dump.json /dump.json',
		main: 'Cmpl.cmpl',
		files: [
			'./Cmpl.cmpl',
			'./doc/cmpl.intro.cmpl',
			'./doc/decl.array.cmpl',
			'./doc/decl.array.literal.cmpl',
			'./doc/decl.array.multidim.cmpl',
			'./doc/decl.array.slicing.cmpl',
			'./doc/decl.dictionary.cmpl',
			'./doc/decl.enum.cmpl',
			'./doc/decl.function.cmpl',
			'./doc/decl.function.constructor.cmpl',
			'./doc/decl.function.pure.cmpl',
			'./doc/decl.function.reflection.cmpl',
			'./doc/decl.inline.cmpl',
			'./doc/decl.inline.constructor.cmpl',
			'./doc/decl.inline.expression.cmpl',
			'./doc/decl.inline.operator.cmpl',
			'./doc/decl.record.cmpl',
			'./doc/decl.record.extend.cmpl',
			'./doc/decl.record.literal.cmpl',
			'./doc/decl.record.member.cmpl',
			'./doc/decl.record.method.cmpl',
			'./doc/decl.record.packed.cmpl',
			'./doc/decl.record.static.cmpl',
			'./doc/decl.variable.cmpl',
			'./doc/expr.assignment.cmpl',
			'./doc/expr.binary.cmpl',
			'./doc/expr.inline.emit.cmpl',
			'./doc/expr.logical.cmpl',
			'./doc/expr.precedence.cmpl',
			'./doc/expr.primary.cmpl',
			'./doc/expr.static.cmpl',
			'./doc/expr.unary.cmpl',
			'./doc/lex.comment.cmpl',
			'./doc/lex.identifier.cmpl',
			'./doc/lex.literal.number.cmpl',
			'./doc/lex.literal.string.cmpl',
			'./doc/lex.operator.cmpl',
			'./doc/stmt.block.cmpl',
			'./doc/stmt.break.cmpl',
			'./doc/stmt.continue.cmpl',
			'./doc/stmt.declaration.cmpl',
			'./doc/stmt.expression.cmpl',
			'./doc/stmt.expression.static.cmpl',
			'./doc/stmt.for.cmpl',
			'./doc/stmt.if.cmpl',
			'./doc/stmt.if.decl.cmpl',
			'./doc/stmt.if.static.cmpl',
			'./doc/stmt.if.static.platform.cmpl',
			'./doc/stmt.inline.file.cmpl',
			'./doc/stmt.return.cmpl',
			'./doc/test.inline.file.included.cmpl',
			'./doc/type.builtin.const.cmpl',
			'./doc/type.builtin.raise.cmpl',
			'./doc/type.builtin.recover.cmpl',
			'./doc/type.builtin.types.cmpl',
			'./doc/vm.instruction.f32.cmpl',
			'./doc/vm.instruction.f64.cmpl',
			'./doc/vm.instruction.i32.cmpl',
			'./doc/vm.instruction.i64.cmpl',
			'./doc/vm.instruction.mem.cmpl',
			'./doc/vm.instruction.p128.cmpl',
			'./doc/vm.instruction.stk.cmpl',
			'./doc/vm.instruction.sys.cmpl',
			'./doc/vm.instruction.u32.cmpl',
			'./doc/vm.instruction.u64.cmpl',
			'./doc/vm.overview.cmpl',
		]
	},
};

(function () {
	// add scripts saved in indexed database
	if (indexedDB.databases != null) {
		workspaceName.innerText = 's';
		indexedDB.databases().then(function(dbs) {
			let prefix = '/workspace-';
			for (db of dbs) {
				let name = db.name;
				if (!name.startsWith(prefix)) {
					continue;
				}
				name = name.substr(prefix.length);
				let url = window.location.origin + window.location.pathname + '#workspace=' + name;
				fileList.innerHTML += '<li class="project" onclick="params.update({workspace: \'' + name + '\'});">' + name +
					'<button class="right" onclick="event.stopPropagation(); rmWorkspace(\'' + name + '\')" title="Remove workspace">-</button>' +
					'</li>'
			}
		}).then(function() {
			for (let demo in projects) {
				fileList.innerHTML += '<li class="project" onclick="params.update(toProject(projects[this.textContent]));">' + demo + '</li>'
			}
		});
	} else {
		terminal.append('Failed to list workspaces, indexedDB.databases not available');
		for (let demo in projects) {
			fileList.innerHTML += '<li class="project" onclick="params.update(toProject(projects[this.textContent]));">' + demo + '</li>'
		}
	}
}());

function toProject(proj) {
	let project = {};

	// set libraries to be used
	if (proj.flags != null) {
		for (let flag of proj.flags) {
			project[flag] = '';
		}
	}

	if (proj.exec != null) {
		project.exec = proj.exec;
	}

	// set files to be downloaded
	if (proj.files != null) {
		let files = [];
		for (let file of proj.files) {
			if (file != null && file.constructor === Object) {
				files.push(file);
				continue;
			}
			if (file.startsWith(proj.base)) {
				file = file.substring(proj.base.length, file.length);
			}
			let base = (proj.root || '') + (proj.base || '');
			if (!base.endsWith('/')) {
				base += '/';
			}
			files.push({
				path: file,
				url: base + file
			});
		}
		project.project = btoa(JSON.stringify(files));
	}

	// set file to be opened after project is loaded
	if (proj.main != null) {
		let main = proj.main;
		if (main.startsWith(proj.base)) {
			main = main.substring(proj.base.length, main.length);
		}
		project.path = main;
	}

	return project;
}
