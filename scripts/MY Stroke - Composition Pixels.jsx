(function () {
    var command = 'MY Stroke - Composition Pixels';
    var strokeMatch = 'MY Contour Studio';
    var effectGroup = 'ADBE Effect Parade';
    var compositingGroup = 'ADBE Effect Built In Params';
    var effectOpacity = 'ADBE Effect Mask Opacity';
    var controlIds = ['0001', '0002', '0003', '0004', '0005', '0006', '0008', '0009', '0012'];
    var solidColorControlIndex = 2;
    var squareCornersId = strokeMatch + '-0011';
    var cornerRoundingId = strokeMatch + '-0035';
    var legacyCornersId = strokeMatch + '-0036';
    var concaveRoundnessId = strokeMatch + '-0037';
    var renderModeId = strokeMatch + '-0038';
    var sharpenId = strokeMatch + '-0013';
    var gradientIds = ['0015', '0016', '0017', '0018'];
    var textureLayerId = strokeMatch + '-0019';
    var textureOffsetId = strokeMatch + '-0020';
    var textureControlIds = ['0022', '0023', '0024'];
    var useChinese = typeof myStrokeUseChinese === 'undefined' ?
        app.isoLanguage === 'zh_CN' : myStrokeUseChinese;

    function require(condition, english, chinese) {
        if (!condition) { throw new Error(useChinese ? chinese : english); }
    }

    function checkProperties(group) {
        if (!group) { return; }
        for (var i = 1; i <= group.numProperties; ++i) {
            var property = group.property(i);
            if (!property) { continue; }
            if (property.propertyType !== PropertyType.PROPERTY) {
                checkProperties(property);
            } else {
                require(!property.canSetExpression || !property.expressionEnabled,
                    'The selected layer has enabled expressions. Precomposing would change their layer or composition context.',
                    '所选图层有启用的表达式，预合成会改变表达式的图层或合成上下文。');
                if (property.propertyValueType === PropertyValueType.LAYER_INDEX &&
                    property.matchName !== textureLayerId) {
                    require(property.numKeys === 0 && property.value <= 0,
                        'An effect on the selected layer references another layer in this composition.',
                        '所选图层的效果引用了当前合成中的其他图层。');
                }
            }
        }
    }

    function getTargetLayer() {
        var project = app.project;
        if (typeof myStrokeTargetLayerId !== 'undefined') {
            var target = project && project.layerByID(myStrokeTargetLayerId);
            require(target && target.containingComp instanceof CompItem &&
                (typeof myStrokeTargetCompId === 'undefined' || target.containingComp.id === myStrokeTargetCompId),
                'Could not find the layer containing this MY Stroke effect.',
                '找不到这个 MY Stroke 所属的图层。');
            return target;
        }
        var comp = project && project.activeItem;
        require(comp instanceof CompItem && comp.selectedLayers.length === 1,
            'Select one 2D raster footage layer in the composition timeline.',
            '请在合成时间轴中选中一个 2D 栅格素材图层。');
        return comp.selectedLayers[0];
    }

    function checkLayer(comp, layer) {
        require(layer instanceof AVLayer && layer.source instanceof FootageItem && layer.hasVideo &&
            !layer.threeDLayer && !layer.adjustmentLayer && !layer.guideLayer && !layer.collapseTransformation,
            'Select a standard 2D raster footage layer.',
            '请选择一个普通 2D 栅格素材图层。');
        require(layer.enabled && !layer.locked, 'Enable visibility and unlock the layer.', '请打开图层可见性并解锁。');
        require(layer.blendingMode === BlendingMode.NORMAL && !layer.preserveTransparency && !layer.solo,
            'Use Normal blending and turn off Solo and Preserve Underlying Transparency.',
            '所选图层须使用正常混合模式，并关闭独奏和保留底层透明度。');
        require(!layer.parent && !layer.hasTrackMatte && !layer.isTrackMatte,
            'The layer must be independent, with no parent or track matte.',
            '所选图层须独立使用，不能有父图层或轨道遮罩。');
        for (var i = 1; i <= comp.numLayers; ++i) {
            var parent = comp.layer(i).parent;
            require(!parent || parent.index !== layer.index,
                'Another layer uses the selected layer as its parent.', '其他图层将所选图层用作父级。');
        }

        var styles = layer.property('ADBE Layer Styles');
        if (styles) {
            for (var j = 1; j <= styles.numProperties; ++j) {
                var style = styles.property(j);
                require(!style || !style.canSetEnabled || !style.enabled,
                    'The selected layer has layer styles that may be affected by other layers in the composition.',
                    '所选图层已有图层样式。图层样式可以受到合成里其他图层的影响。');
            }
        }
        checkProperties(layer.property('ADBE Transform Group'));
        checkProperties(layer.property('ADBE Mask Parade'));
        checkProperties(layer.property(effectGroup));
        var remap = layer.property('ADBE Time Remapping');
        require(!remap || !remap.expressionEnabled,
            'Time Remapping on the selected layer has an enabled expression.',
            '所选图层的时间重映射有启用的表达式。');
    }

    function readControl(property, keepSpatialPath) {
        require(property && (!property.canSetExpression || !property.expression),
            'Stroke parameters with expressions cannot be moved outside the precomposition.',
            '已有描边参数包含表达式，无法迁移到预合成外层。');
        var control = { keys: [] };
        if (property.numKeys === 0) {
            control.value = property.value;
            return control;
        }
        for (var i = 1; i <= property.numKeys; ++i) {
            var key = {
                time: property.keyTime(i), value: property.keyValue(i),
                inType: property.keyInInterpolationType(i), outType: property.keyOutInterpolationType(i),
                label: property.keyLabel(i)
            };
            if (key.inType === KeyframeInterpolationType.BEZIER || key.outType === KeyframeInterpolationType.BEZIER) {
                key.inEase = property.keyInTemporalEase(i);
                key.outEase = property.keyOutTemporalEase(i);
                key.continuous = property.keyTemporalContinuous(i);
                key.autoBezier = property.keyTemporalAutoBezier(i);
            }
            if (keepSpatialPath && property.isSpatial) {
                key.spatialIn = property.keyInSpatialTangent(i);
                key.spatialOut = property.keyOutSpatialTangent(i);
                key.spatialContinuous = property.keySpatialContinuous(i);
                key.spatialAutoBezier = property.keySpatialAutoBezier(i);
                key.roving = property.keyRoving(i);
            }
            control.keys.push(key);
        }
        return control;
    }

    function writeControl(property, control) {
        if (control.keys.length === 0) {
            property.setValue(control.value);
            return;
        }
        var i;
        for (i = 0; i < control.keys.length; ++i) {
            property.setValueAtTime(control.keys[i].time, control.keys[i].value);
        }
        for (i = 0; i < control.keys.length; ++i) {
            var keyIndex = i + 1;
            var key = control.keys[i];
            property.setInterpolationTypeAtKey(keyIndex, key.inType, key.outType);
            if (key.inEase) {
                property.setTemporalEaseAtKey(keyIndex, key.inEase, key.outEase);
                if (key.inType === KeyframeInterpolationType.BEZIER && key.outType === KeyframeInterpolationType.BEZIER) {
                    property.setTemporalContinuousAtKey(keyIndex, key.continuous);
                    property.setTemporalAutoBezierAtKey(keyIndex, key.autoBezier);
                }
            }
            if (key.spatialIn) {
                property.setSpatialAutoBezierAtKey(keyIndex, false);
                property.setSpatialContinuousAtKey(keyIndex, false);
                property.setSpatialTangentsAtKey(keyIndex, key.spatialIn, key.spatialOut);
                property.setSpatialContinuousAtKey(keyIndex, key.spatialContinuous);
                property.setSpatialAutoBezierAtKey(keyIndex, key.spatialAutoBezier);
            }
            property.setLabelAtKey(keyIndex, key.label);
        }
        for (i = 0; i < control.keys.length; ++i) {
            if (control.keys[i].roving) { property.setRovingAtKey(i + 1, true); }
        }
    }

    function roundingFromSquareCorners(squareCorners) {
        var rounding = { keys: [] };
        if (squareCorners.keys.length === 0) {
            rounding.value = squareCorners.value ? 0 : 100;
            return rounding;
        }
        for (var i = 0; i < squareCorners.keys.length; ++i) {
            var key = squareCorners.keys[i];
            rounding.keys.push({
                time: key.time, value: key.value ? 0 : 100,
                inType: key.inType, outType: key.outType, label: key.label
            });
        }
        return rounding;
    }

    function hasPointGradient(mode) {
        if (mode.value === 3) { return true; }
        for (var i = 0; i < mode.keys.length; ++i) {
            if (mode.keys[i].value === 3) { return true; }
        }
        return false;
    }

    function hasAnimatedTransform(layer) {
        if (layer.autoOrient !== AutoOrientType.NO_AUTO_ORIENT) { return true; }
        var transform = layer.property('ADBE Transform Group');
        var names = ['ADBE Anchor Point', 'ADBE Position', 'ADBE Scale', 'ADBE Rotate Z'];
        for (var i = 0; i < names.length; ++i) {
            var property = transform.property(names[i]);
            if (property.numKeys > 1 || property.expressionEnabled) { return true; }
            if (property.isSeparationLeader && property.dimensionsSeparated) {
                for (var axis = 0; axis < 2; ++axis) {
                    var follower = property.getSeparationFollower(axis);
                    if (follower.numKeys > 1 || follower.expressionEnabled) { return true; }
                }
            }
        }
        return false;
    }

    function similarityScale(x, y) {
        var xLength = x[0] * x[0] + x[1] * x[1];
        var yLength = y[0] * y[0] + y[1] * y[1];
        var dot = x[0] * y[0] + x[1] * y[1];
        var tolerance = Math.max(xLength, yLength) * 0.0001;
        return xLength > 0 && Math.abs(xLength - yLength) <= tolerance &&
            Math.abs(dot) <= tolerance ? Math.sqrt(xLength) : 0;
    }

    function transformGradientPoints(layer, stroke) {
        var points = [stroke.gradient[0], stroke.gradient[2]];
        if (!points[0] && !points[1]) { return; }
        var keepAppearance = hasPointGradient(stroke.controls[0]);
        require(!keepAppearance || !hasAnimatedTransform(layer),
            'Converting a Point Gradient requires fixed Position, Anchor Point, Scale, and Rotation.',
            '轴向渐变需要位置、锚点、缩放和旋转保持固定，才能迁移到合成像素。');

        var origin = layer.sourcePointToComp([0, 0]);
        var xPoint = layer.sourcePointToComp([1, 0]);
        var yPoint = layer.sourcePointToComp([0, 1]);
        var x = [xPoint[0] - origin[0], xPoint[1] - origin[1]];
        var y = [yPoint[0] - origin[0], yPoint[1] - origin[1]];
        var sourcePar = layer.source.pixelAspect;
        var compPar = layer.containingComp.pixelAspect;
        var physicalScale = similarityScale([x[0] * compPar / sourcePar, x[1] / sourcePar],
            [y[0] * compPar, y[1]]);
        require(!keepAppearance || physicalScale > 0,
            'A Point Gradient requires uniform scaling to preserve its colors during conversion.',
            '轴向渐变需要等比例缩放，才能保留迁移前的颜色分布。');

        function transformVector(value) {
            return [x[0] * value[0] + y[0] * value[1], x[1] * value[0] + y[1] * value[1]];
        }
        function transformPoint(value) {
            var vector = transformVector(value);
            return [vector[0] + origin[0], vector[1] + origin[1]];
        }
        function scaleEase(ease, factors) {
            var scaled = [];
            for (var i = 0; i < ease.length; ++i) {
                scaled.push(new KeyframeEase(ease[i].speed * factors[i], ease[i].influence));
            }
            return scaled;
        }

        var spatialScale = similarityScale(x, y);
        var diagonal = Math.abs(x[1]) + Math.abs(y[0]) <= spatialScale * 0.0001;
        for (var i = 0; i < points.length; ++i) {
            var point = points[i];
            if (!point) { continue; }
            if (point.keys.length === 0) { point.value = transformPoint(point.value); }
            for (var j = 0; j < point.keys.length; ++j) {
                var key = point.keys[j];
                key.value = transformPoint(key.value);
                if (key.spatialIn) {
                    require(!keepAppearance || spatialScale > 0,
                        'The Point Gradient endpoint path cannot be preserved at this pixel aspect ratio.',
                        '轴向渐变的端点动效无法在当前像素长宽比下保持原路径。');
                    key.spatialIn = transformVector(key.spatialIn);
                    key.spatialOut = transformVector(key.spatialOut);
                }
                if (key.inEase) {
                    var factors = key.spatialIn && spatialScale ? [spatialScale] :
                        (!key.spatialIn && diagonal && key.inEase.length === 2 ? [x[0], y[1]] : null);
                    require(!keepAppearance || factors,
                        'The Point Gradient endpoint easing cannot be preserved with the current layer transform.',
                        '轴向渐变的端点缓动无法在当前图层变换下准确迁移。');
                    if (factors) {
                        key.inEase = scaleEase(key.inEase, factors);
                        key.outEase = scaleEase(key.outEase, factors);
                    }
                }
            }
        }
    }

    function readExistingStroke(layer) {
        var effects = layer.property(effectGroup);
        require(effects && effects.canAddProperty(strokeMatch),
            'MY Stroke was not found. Install the plug-in and restart After Effects.',
            '找不到 MY Stroke。请安装插件并重新启动 After Effects。');
        var result = null;
        for (var i = 1; i <= effects.numProperties; ++i) {
            var effect = effects.property(i);
            if (effect.matchName !== strokeMatch) { continue; }
            require(i === effects.numProperties,
                'To move an existing stroke, keep one MY Stroke and place it last in the effect stack.',
                '如要迁移现有描边，请仅保留一个 MY Stroke 并把它放在效果列表末尾。');
            result = { name: effect.name, enabled: effect.enabled && layer.effectsActive, controls: [], gradient: [] };
            for (var j = 0; j < controlIds.length; ++j) {
                result.controls.push(readControl(effect.property(strokeMatch + '-' + controlIds[j])));
            }
            var squareCorners = effect.property(squareCornersId);
            if (squareCorners) { result.squareCorners = readControl(squareCorners); }
            var cornerRounding = effect.property(cornerRoundingId);
            var legacyCorners = effect.property(legacyCornersId);
            if (cornerRounding && !(legacyCorners && legacyCorners.value)) {
                result.cornerRounding = readControl(cornerRounding);
            }
            var concaveRoundness = effect.property(concaveRoundnessId);
            if (concaveRoundness) { result.concaveRoundness = readControl(concaveRoundness); }
            var renderMode = effect.property(renderModeId);
            if (renderMode) { result.renderMode = readControl(renderMode); }
            var sharpen = effect.property(sharpenId);
            if (sharpen) { result.sharpen = readControl(sharpen); }
            for (var g = 0; g < gradientIds.length; ++g) {
                var parameter = effect.property(strokeMatch + '-' + gradientIds[g]);
                result.gradient.push(parameter ? readControl(parameter, g % 2 === 0) : null);
            }
            var textureLayer = effect.property(textureLayerId);
            var textureOffset = effect.property(textureOffsetId);
            if (textureLayer && textureOffset) {
                var index = textureLayer.value;
                var texture = index > 0 ? layer.containingComp.layer(index) : null;
                result.texture = {
                    layerId: texture ? texture.id : 0,
                    self: texture && texture.id === layer.id,
                    offset: readControl(textureOffset, true),
                    controls: []
                };
                for (var t = 0; t < textureControlIds.length; ++t) {
                    var textureControl = effect.property(strokeMatch + '-' + textureControlIds[t]);
                    result.texture.controls.push(textureControl ? readControl(textureControl) : null);
                }
            }
            var compositing = effect.property(compositingGroup);
            if (compositing) {
                var masks = compositing.property('ADBE Effect Mask Parade');
                require(!masks || masks.numProperties === 0,
                    'MY Stroke cannot be moved because its Compositing Options reference layer masks.',
                    '已有 MY Stroke 的合成选项引用了图层遮罩，无法迁移。');
                var opacity = compositing.property(effectOpacity);
                if (opacity) { result.opacity = readControl(opacity); }
            }
        }
        return result;
    }

    function applyStroke(outerLayer, existing, autoSharpen) {
        var stroke = outerLayer.property(effectGroup).addProperty(strokeMatch);
        require(stroke, 'Could not add MY Stroke to the outer precomposition layer.',
            '无法把 MY Stroke 添加到预合成外层。');
        var sharpen = stroke.property(sharpenId);
        if (sharpen) {
            var saved = existing && existing.sharpen;
            if (saved && (saved.value || saved.keys.length)) {
                writeControl(sharpen, saved);
            } else if (autoSharpen) {
                sharpen.setValue(1);
            }
        }
        if (!existing) { return; }
        if (existing.name !== 'Contour Studio') { stroke.name = existing.name; }
        var mode = stroke.property(strokeMatch + '-' + controlIds[0]);
        if (existing.texture) {
            mode.setValue(5);
            var texture = existing.texture.self ? outerLayer :
                (existing.texture.layerId ? app.project.layerByID(existing.texture.layerId) : null);
            stroke.property(textureLayerId).setValue(texture ? texture.index : 0);
            writeControl(stroke.property(textureOffsetId), existing.texture.offset);
            for (var t = 0; t < textureControlIds.length; ++t) {
                var textureControl = existing.texture.controls[t];
                if (textureControl) {
                    writeControl(stroke.property(strokeMatch + '-' + textureControlIds[t]), textureControl);
                }
            }
        }
        // Expose each set of controls before writing it through AE scripting.
        mode.setValue(1);
        writeControl(stroke.property(strokeMatch + '-' + controlIds[solidColorControlIndex]),
            existing.controls[solidColorControlIndex]);
        mode.setValue(3);
        for (var i = 1; i < controlIds.length; ++i) {
            if (i === solidColorControlIndex) { continue; }
            writeControl(stroke.property(strokeMatch + '-' + controlIds[i]), existing.controls[i]);
        }
        var cornerRounding = stroke.property(cornerRoundingId);
        if (cornerRounding) {
            var rounding = existing.cornerRounding ||
                (existing.squareCorners ? roundingFromSquareCorners(existing.squareCorners) : null);
            if (rounding) { writeControl(cornerRounding, rounding); }
        } else if (existing.squareCorners) {
            var squareCorners = stroke.property(squareCornersId);
            if (squareCorners) { writeControl(squareCorners, existing.squareCorners); }
        }
        var concaveRoundness = stroke.property(concaveRoundnessId);
        if (concaveRoundness && existing.concaveRoundness) {
            writeControl(concaveRoundness, existing.concaveRoundness);
        }
        var renderMode = stroke.property(renderModeId);
        if (renderMode && existing.renderMode) { writeControl(renderMode, existing.renderMode); }
        for (var g = 0; g < gradientIds.length; ++g) {
            if (existing.gradient[g]) {
                writeControl(stroke.property(strokeMatch + '-' + gradientIds[g]), existing.gradient[g]);
            }
        }
        writeControl(mode, existing.controls[0]);
        if (existing.opacity) {
            writeControl(stroke.property(compositingGroup).property(effectOpacity), existing.opacity);
        }
        stroke.enabled = existing.enabled;
    }

    function isPlainSource(layer, existing) {
        var masks = layer.property('ADBE Mask Parade');
        return (!masks || masks.numProperties === 0) &&
            layer.property(effectGroup).numProperties === (existing ? 1 : 0) &&
            !layer.motionBlur && !layer.timeRemapEnabled && !layer.frameBlending && !layer.source.useProxy;
    }

    function addSolidShape(precomp, layer) {
        var shape = null;
        try {
            shape = precomp.layers.addShape();
            shape.name = layer.name + ' - MY Stroke Shape';
            shape.startTime = layer.startTime;
            shape.inPoint = layer.inPoint;
            shape.outPoint = layer.outPoint;
            shape.moveBefore(layer);

            var transform = shape.property('ADBE Transform Group');
            transform.property('ADBE Anchor Point').setValue([0, 0]);
            transform.property('ADBE Position').setValue([0, 0]);
            shape.setParentWithJump(layer);
            transform.property('ADBE Opacity').expression = 'parent.transform.opacity';

            var source = layer.source;
            var vectors = shape.property('ADBE Root Vectors Group');
            var rect = vectors.addProperty('ADBE Vector Shape - Rect');
            rect.property('ADBE Vector Rect Size').setValue([source.width, source.height]);
            rect.property('ADBE Vector Rect Position').setValue([source.width / 2, source.height / 2]);
            var fill = vectors.addProperty('ADBE Vector Graphic - Fill');
            var color = source.mainSource.color;
            fill.property('ADBE Vector Fill Color').setValue([color[0], color[1], color[2], 1]);

            layer.enabled = false;
            return true;
        } catch (error) {
            if (shape) { shape.remove(); }
            return false;
        }
    }

    var changed = false;
    try {
        var layer = getTargetLayer();
        var comp = layer.containingComp;
        checkLayer(comp, layer);
        var existing = readExistingStroke(layer);
        if (existing) { transformGradientPoints(layer, existing); }
        var plain = isPlainSource(layer, existing);
        var mainSource = layer.source.mainSource;
        var isSolid = mainSource instanceof SolidSource;
        var opacity = layer.property('ADBE Transform Group').property('ADBE Opacity');
        var opaque = plain && opacity.numKeys === 0 && opacity.value === 100 &&
            (isSolid || mainSource.hasAlpha === false || mainSource.alphaMode === AlphaMode.IGNORE);
        var canUseShape = plain && isSolid && Math.abs(layer.source.pixelAspect - comp.pixelAspect) < 0.000001;
        var index = layer.index;
        var name = layer.name;
        var label = layer.label;

        app.beginUndoGroup(command);
        try {
            var precomp = comp.layers.precompose([index], name + ' - MY Stroke', true);
            changed = true;
            var outer = comp.layer(index);
            require(precomp && outer.source && outer.source.id === precomp.id &&
                precomp.width === comp.width && precomp.height === comp.height,
                'After Effects returned unexpected precomposition dimensions or layer order.',
                'After Effects 返回了意外的预合成尺寸或图层顺序。');
            outer.name = name;
            outer.label = label;
            if (outer.collapseTransformation) { outer.collapseTransformation = false; }

            precomp.motionBlur = comp.motionBlur;
            precomp.shutterAngle = comp.shutterAngle;
            precomp.shutterPhase = comp.shutterPhase;
            precomp.motionBlurSamplesPerFrame = comp.motionBlurSamplesPerFrame;
            precomp.motionBlurAdaptiveSampleLimit = comp.motionBlurAdaptiveSampleLimit;
            precomp.frameBlending = comp.frameBlending;

            var inner = precomp.layer(1);
            var usedShape = canUseShape && addSolidShape(precomp, inner);
            applyStroke(outer, existing, opaque && !usedShape);
            if (existing) {
                // AE can drop the original effect when its layer reference crosses the precomp boundary.
                var innerEffects = inner.property(effectGroup);
                var oldStroke = innerEffects.numProperties ? innerEffects.property(strokeMatch) : null;
                if (oldStroke) { oldStroke.remove(); }
            }
            outer.selected = true;
        } finally {
            app.endUndoGroup();
        }
    } catch (error) {
        var undoHint = useChinese ? '可撤销一次恢复运行前的图层。' : 'Undo once to restore the original layers.';
        alert(error.message + (changed ? '\n' + undoHint : ''), command);
    }
}());
