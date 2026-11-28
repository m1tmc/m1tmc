// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import net.bytebuddy.asm.AsmVisitorWrapper;
import net.bytebuddy.description.field.FieldDescription;
import net.bytebuddy.description.field.FieldList;
import net.bytebuddy.description.method.MethodList;
import net.bytebuddy.description.type.TypeDescription;
import net.bytebuddy.implementation.Implementation;
import net.bytebuddy.jar.asm.ClassReader;
import net.bytebuddy.jar.asm.ClassVisitor;
import net.bytebuddy.jar.asm.ClassWriter;
import net.bytebuddy.jar.asm.Label;
import net.bytebuddy.jar.asm.MethodVisitor;
import net.bytebuddy.jar.asm.Opcodes;
import net.bytebuddy.jar.asm.Type;
import net.bytebuddy.pool.TypePool;

final class LegacyMouseVisitor extends AsmVisitorWrapper.AbstractBase {
    private final String method;
    private final String descriptor;

    LegacyMouseVisitor(String method, String descriptor) {
        this.method = method;
        this.descriptor = descriptor;
    }

    @Override
    public int mergeWriter(int flags) {
        return flags | ClassWriter.COMPUTE_FRAMES | ClassWriter.COMPUTE_MAXS;
    }

    @Override
    public int mergeReader(int flags) {
        return flags | ClassReader.EXPAND_FRAMES;
    }

    @Override
    public ClassVisitor wrap(TypeDescription type, ClassVisitor visitor, Implementation.Context context, TypePool pool, FieldList<FieldDescription.InDefinedShape> fields, MethodList<?> methods, int writerFlags, int readerFlags) {
        return new ClassVisitor(Opcodes.ASM9, visitor) {
            private int polls;

            @Override
            public MethodVisitor visitMethod(int access, String name, String desc, String signature, String[] exceptions) {
                MethodVisitor original = super.visitMethod(access, name, desc, signature, exceptions);

                if (!name.equals(method) || !desc.equals(descriptor)) {
                    return original;
                }

                return new MethodVisitor(Opcodes.ASM9, original) {
                    @Override
                    public void visitMethodInsn(int opcode, String owner, String name, String desc, boolean isInterface) {
                        if (
                            opcode != Opcodes.INVOKESTATIC ||
                            !owner.equals("org/lwjgl/input/Mouse") ||
                            !name.equals("next") ||
                            !desc.equals("()Z")
                        ) {
                            super.visitMethodInsn(opcode, owner, name, desc, isInterface);
                            return;
                        }

                        ++polls;
                        Label retry = new Label();
                        Label start = new Label();
                        Label end = new Label();
                        Label failure = new Label();
                        Label ready = new Label();

                        visitLabel(retry);
                        super.visitMethodInsn(opcode, owner, name, desc, isInterface);
                        visitInsn(Opcodes.DUP);
                        visitJumpInsn(Opcodes.IFEQ, ready);

                        visitTryCatchBlock(start, end, failure, "java/lang/Throwable");
                        visitLabel(start);
                        super.visitMethodInsn(Opcodes.INVOKESTATIC, "java/lang/ClassLoader", "getSystemClassLoader", "()Ljava/lang/ClassLoader;", false);
                        visitLdcInsn("com.m1tmc.agent.client.ClientInputCapture");
                        super.visitMethodInsn(Opcodes.INVOKEVIRTUAL, "java/lang/ClassLoader", "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;", false);

                        visitLdcInsn("legacyMouse");
                        visitInsn(Opcodes.ICONST_1);
                        visitTypeInsn(Opcodes.ANEWARRAY, "java/lang/Class");
                        visitInsn(Opcodes.DUP);
                        visitInsn(Opcodes.ICONST_0);
                        visitLdcInsn(Type.getType(Object.class));
                        visitInsn(Opcodes.AASTORE);
                        super.visitMethodInsn(Opcodes.INVOKEVIRTUAL, "java/lang/Class", "getMethod", "(Ljava/lang/String;[Ljava/lang/Class;)Ljava/lang/reflect/Method;", false);

                        visitInsn(Opcodes.ACONST_NULL);
                        visitInsn(Opcodes.ICONST_1);
                        visitTypeInsn(Opcodes.ANEWARRAY, "java/lang/Object");
                        visitInsn(Opcodes.DUP);
                        visitInsn(Opcodes.ICONST_0);
                        visitVarInsn(Opcodes.ALOAD, 0);
                        visitInsn(Opcodes.AASTORE);
                        super.visitMethodInsn(Opcodes.INVOKEVIRTUAL, "java/lang/reflect/Method", "invoke", "(Ljava/lang/Object;[Ljava/lang/Object;)Ljava/lang/Object;", false);

                        visitTypeInsn(Opcodes.CHECKCAST, "java/lang/Boolean");
                        super.visitMethodInsn(Opcodes.INVOKEVIRTUAL, "java/lang/Boolean", "booleanValue", "()Z", false);

                        visitLabel(end);
                        visitJumpInsn(Opcodes.IFEQ, ready);
                        visitInsn(Opcodes.POP);
                        visitJumpInsn(Opcodes.GOTO, retry);

                        visitLabel(failure);
                        visitInsn(Opcodes.POP);
                        visitInsn(Opcodes.ICONST_1);
                        visitLabel(ready);
                    }
                };
            }

            @Override
            public void visitEnd() {
                if (polls != 1) {
                    throw new IllegalStateException("Expected one LWJGL2 event polling site in the exact client method; found " + polls);
                }

                super.visitEnd();
            }
        };
    }
}
